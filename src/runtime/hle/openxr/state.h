#pragma once
#include "hle/openxr/openxr.h"
#include "xr/adaptive_resolution.h"
#include "xr/session.h"
#include "xr/sanitize.h"
#include "xr/sampler.h"
#include "xr/xr_images.h"
#include "xr/color_images.h"
#include "xr/guest_images.h"
#include "hle/vulkan/full_rate_image.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <set>
#include <span>
#include <unordered_map>
#include <vector>

namespace venture::vulkan {
struct ImageOwnership;
}
namespace venture::hle::openxr {
using namespace venture::xr;
struct Object {
  std::string type;
  std::uintptr_t parent;
  std::string_view parent_type;
};
// OpenXR handles are unique only within their type: a runtime may give an instance and a session the
// same value (Virtual Desktop's VDXR numbers both from 1). Type names are string literals.
using ObjectKey = std::pair<std::string_view, std::uintptr_t>;
struct ObjectHash {
  std::size_t operator()(ObjectKey k) const noexcept {
    // A runtime can reuse a handle across types. Hash the handle bits and
    // length cheaply. Equality still compares the full type name and handle.
    return std::hash<std::uintptr_t>{}(k.second) ^ k.first.size();
  }
};
template <class H> constexpr std::string_view handle_type();
#define VENTURE_XR_HANDLE_TYPE(T) \
  template <> constexpr std::string_view handle_type<T>() { return #T; }
VENTURE_XR_HANDLE_TYPE(XrInstance)
VENTURE_XR_HANDLE_TYPE(XrSession)
VENTURE_XR_HANDLE_TYPE(XrSpace)
VENTURE_XR_HANDLE_TYPE(XrAction)
VENTURE_XR_HANDLE_TYPE(XrActionSet)
VENTURE_XR_HANDLE_TYPE(XrSwapchain)
VENTURE_XR_HANDLE_TYPE(XrHandTrackerEXT)
VENTURE_XR_HANDLE_TYPE(XrFoveationProfileFB)
VENTURE_XR_HANDLE_TYPE(XrPassthroughFB)
VENTURE_XR_HANDLE_TYPE(XrPassthroughLayerFB)
VENTURE_XR_HANDLE_TYPE(XrPassthroughColorLutMETA)
VENTURE_XR_HANDLE_TYPE(XrGeometryInstanceFB)
VENTURE_XR_HANDLE_TYPE(XrTriangleMeshFB)
VENTURE_XR_HANDLE_TYPE(XrDebugUtilsMessengerEXT)
#undef VENTURE_XR_HANDLE_TYPE
struct AndroidSurface;
struct Foveation {
  XrFoveationLevelFB level;
  float vertical;
  XrFoveationDynamicFB dynamic;
};
struct Swapchain {
  XrSwapchain handle{}; // stable, guest-only identity
  std::unique_ptr<std::uint64_t> identity;
  std::unique_ptr<GuestImages> backing;
  XrSwapchain host_handle{};
  XrSwapchainCreateInfo host_info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  std::vector<XrSwapchainImageVulkanKHR> host_images;
  std::uint64_t release_serial = 0, host_serial = 0, last_submitted = 0;
  XrColorSpaceFB host_color = XR_COLOR_SPACE_UNMANAGED_FB;
  // A layer this frame asked for XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB;
  // the host copy reverses rows and layer rects mirror (map_subimage).
  bool flip_rows = false, host_flip = false, host_opaque = false, host_premultiplied = false;
  float host_underlay = 1; // reconstruction opacity carried by the host copy's alpha (1: none)
  std::optional<std::array<float, 3>> host_key; // color key passthrough drawn into the host copy
  bool rect_clipped = false; // logged once (map_subimage)
  std::uint64_t host_copies = 0; // copies into the host chain, for the eye slice check (prepare_swapchains)
  std::int32_t released_index = -1;
  std::uint32_t next_index = 0, host_index = 0;
  bool static_acquired = false;
  XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  ImageDesc desc{};
  std::vector<XrSwapchainImageVulkanKHR> images;
  bool full_rate_resource_requested = false;
  // A depth/stencil chain the host offers no format for: the guest renders to
  // it, and the depth it carries never reaches the host (PresentationLayers).
  bool guest_only = false;
  std::unique_ptr<vulkan::FullRateImage> full_rate_resource;
  std::vector<std::uint32_t> textures;
  // alpha_images: the passthrough-alpha shader (opaque withdrawal, underlay opacity).
  std::unique_ptr<ColorImages> color_images, alpha_images;
  // OpenXR permits multiple outstanding acquisitions. Wait and release apply
  // to the oldest acquired image, independently of the returned image index.
  std::deque<std::uint32_t> acquired;
  bool waited = false;
  bool ever_submitted = false;
  bool operation_in_progress = false; // pins host images across unlocked waits
  XrSwapchainStateSamplerVulkanFB sampler_vulkan = default_sampler();
  SamplerOpenGLES sampler_gles{};
  XrSwapchainStateSamplerVulkanFB sampler_host = default_sampler();
  bool sampler_updated = false;
  XrFoveationProfileFB profile{};
  XrSwapchainStateFoveationFlagsFB foveation_flags = 0;
  Foveation foveation_requested{XR_FOVEATION_LEVEL_NONE_FB, 0, XR_FOVEATION_DYNAMIC_DISABLED_FB};
  std::shared_ptr<AndroidSurface> android_surface;
  // Graphics surfaces use GL row order for composition (CitraVR). Decoded
  // video starts at the top (Arkham Shadow). Track the published image so
  // a new producer cannot change orientation before its frame is displayed.
  bool surface_bottom_up = false;
  bool flip_for_layer(bool vertical_flip) const { return vertical_flip != surface_bottom_up; }
  // Zero-copy (docs/design/zero-copy-eyes.md): the host chain whose images are
  // `images`, which the game renders into directly. Its acquire, wait and
  // release map onto the host's; host_handle above is then only a presentation
  // chain for frames that need a copy (flip, alpha pass, scaling).
  XrSwapchain direct_handle{};
  // Host images acquired by the game or Venture, in host acquisition order.
  // The host releases its oldest waited image, so a held image is the front.
  std::deque<std::uint32_t> host_acquired;
  std::vector<std::uint8_t> host_unwaited, initialized;  // per image
  // The game's latest released image, still Venture's: given back to the host
  // at the end of the frame that presents it, when the next one replaces it,
  // or before the game's next wait (OpenXR waits one image at a time).
  std::optional<std::uint32_t> held;
  // Every frame presents through host_handle with a copy, so direct_handle is
  // never composited: after the game used an image that was the host's
  // (ImageOwnership), or a consumer needed one after it went back.
  bool copy_always = false;
  // This frame: the layer names direct_handle (no copy), and the held image is
  // released when the frame is handed to the host (release_direct_images).
  bool present_direct = false, release_direct = false;
  bool eye_observed = false;
  std::uint64_t direct_frames = 0;  // releases presented without a copy
  std::vector<std::shared_ptr<vulkan::ImageOwnership>> ownership;  // per image
};
struct State {
  std::recursive_mutex mutex;
  // The guest keeps its original session and spaces across a host restart.
  struct Reconnect {
    XrSession guest{};
    enum class Phase { normal, resuming, stopping, waiting, recreated };
    Phase phase = Phase::normal;
    XrTime loss_time{};
    std::int64_t retry_ns = 0;
    std::map<XrSpace, XrReferenceSpaceCreateInfo> references;
    std::map<XrSpace, XrActionSpaceCreateInfo> actions;
    std::map<XrSpace, XrSpace> spaces;
    std::vector<XrActionSet> sets;
  } reconnect;
  bool instance_live = false, gles = false;
  XrVersion api_version = XR_MAKE_VERSION(1, 0, 0);
  GuestAddr vm = 0, context = 0;
  XrGraphicsBindingVulkanKHR graphics{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
  std::uint32_t guest_graphics_queue_index = 0;
  // GPUs Venture named for a game's VkInstance after the host refused that
  // query (xrGetVulkanGraphicsDevice2KHR), with their instance.
  std::map<VkPhysicalDevice, VkInstance> vouched_vulkan_gpus;
  std::set<std::string, std::less<>> enabled;
  std::unordered_map<ObjectKey, Object, ObjectHash> objects;
  std::map<XrSwapchain, Swapchain> swapchains;
  AdaptiveResolution adaptive_resolution;
  std::uint64_t presentation_epoch = 0;
  std::size_t host_swapchain_limit = 0; // learned from XR_ERROR_LIMIT_REACHED, zero means unknown
  std::uint64_t host_evictions = 0;
  std::map<XrFoveationProfileFB, std::unique_ptr<Foveation>> foveation;
  struct Action {
    XrActionType type;
    std::vector<XrPath> subactions;
    // Mobile SDKs use hand-specific output on an aggregate vibration action.
    // Keep the original declaration, while the native action explicitly
    // declares every core user path so targeting stays valid and per-device.
    std::vector<XrPath> native_haptic_subactions;
    std::span<const XrPath> haptic_subactions() const {
      return native_haptic_subactions.empty() ? std::span<const XrPath>(subactions)
                                             : std::span<const XrPath>(native_haptic_subactions);
    }
  };
  std::map<XrAction, Action> actions;
  std::map<XrSession, std::set<std::uintptr_t>> attached_sets;
  // XR_META_performance_metrics answered without the host: whether each session enabled it.
  std::map<XrSession, bool> performance_metrics;
  struct Hand {
    bool left;
    std::array<bool, 4> pinching{};
    // XR_EXT_hand_tracking_data_source answered without the host: the sources
    // the guest asked for (none: the Quest default, free hands).
    std::vector<XrHandTrackingDataSourceEXT> requested_sources;
  };
  std::map<XrHandTrackerEXT, Hand> hands;
  std::deque<XrEventDataBuffer> events;
  // XR_FB_spatial_entity without the host (spatial.cpp): anchors are host LOCAL
  // reference spaces fixed where the guest placed them.
  struct SpatialAnchor {
    XrSession session{};
    XrUuidEXT uuid{};
    XrPosef pose{};  // in host LOCAL (a room entity's: in host STAGE)
    bool locatable = true, storable = true;
    int scene = -1;  // index in `room` for a room entity's anchor
  };
  // XR_FB_scene without the host: the room a scene capture sets up, as a Quest's
  // Space Setup leaves one. A room anchor contains a floor, a ceiling and four
  // walls around the host's play area (spatial.cpp). Empty until a capture.
  struct SceneEntity {
    // mesh: the room's global mesh, at the floor's centre, Y up.
    enum class Kind { room, floor, ceiling, wall, mesh } kind = Kind::room;
    std::array<std::uint8_t, XR_UUID_SIZE_EXT> uuid{};
    XrPosef pose{};       // in host STAGE: the plane is the XY plane, +Z its normal into the room
    XrRect2Df bounds{};   // a plane's rectangle in its XY plane; the mesh's floor (X, Z)
    std::vector<XrVector2f> boundary;  // a plane's outline, counterclockwise about +Z
  };
  std::vector<SceneEntity> room;
  // Spaces the guest destroyed while a session ran. A Quest compositor still accepts
  // them in the frame in flight (Unity's render thread submits on the app space its
  // main thread just replaced at a recenter); the host copy goes once no frame uses it.
  std::vector<XrSpace> retired_spaces;
  std::map<XrSpace, SpatialAnchor> anchors;
  // XR_FB_spatial_entity_storage: anchors saved to LOCAL storage, by UUID, for
  // this process (host LOCAL coordinates do not outlive the host session).
  std::map<std::array<std::uint8_t, XR_UUID_SIZE_EXT>, XrPosef> saved_anchors;
  // XR_FB_spatial_entity_query results awaiting xrRetrieveSpaceQueryResultsFB.
  std::map<std::uint64_t, std::vector<XrSpaceQueryResultFB>> space_queries;
  std::uint64_t next_request = 1;
  XrColorSpaceFB color_space = XR_COLOR_SPACE_REC709_FB;
  bool color_spaces_logged = false, color_space_set_logged = false;
  // The live instance when XR_KHR_convert_timespec_time is enabled. The time
  // conversions read only this and a fixed clock offset, so they skip mutex,
  // which xrEndFrame holds while validating the frame.
  std::atomic<XrInstance> timespec_instance{};
};
State &state();
inline XrSession host_session(XrSession guest) {
  return guest == state().reconnect.guest ? session().handle : guest;
}
inline XrSpace host_space(XrSpace guest) {
  const auto& spaces = state().reconnect.spaces;
  if (spaces.empty()) return guest;
  auto it = spaces.find(guest);
  return it == spaces.end() ? guest : it->second;
}
template <class H> std::uintptr_t key(H h) { return reinterpret_cast<std::uintptr_t>(h); }
template <class H> bool valid_handle(H h, std::string_view type) {
  return h && state().objects.contains({type, key(h)});
}
// A host can recycle a space number from the old session while the game
// still knows it. Keep newly created spaces distinct from live and retired
// guest handles until the frame referencing a retired space has finished.
inline XrSpace guest_space(XrSpace native) {
  auto& r = state().reconnect;
  if (r.spaces.empty()) return native;
  auto guest = native;
  while (r.spaces.contains(guest) || valid_handle(guest, "XrSpace"))
    guest = reinterpret_cast<XrSpace>(key(guest) + 1);
  if (guest != native) r.spaces.emplace(guest, native);
  return guest;
}
template <class H, class P> void track_handle(H h, const char *type, P parent) {
  state().objects[{type, key(h)}] = {type, key(parent), parent ? handle_type<P>() : std::string_view{}};
}
void forget_object(const ObjectKey&);
// A destroyed space stops being a spatial anchor (spatial.cpp).
void forget_spatial_anchor(XrSpace);
// False for a spatial anchor whose locatable component the guest disabled.
bool anchor_locatable(XrSpace);
// A completion event for the guest's next xrPollEvent.
template <class E> void queue_event(const E& event) {
  static_assert(sizeof(E) <= sizeof(XrEventDataBuffer));
  XrEventDataBuffer buffer{};
  std::memcpy(&buffer, &event, sizeof(event));
  state().events.push_back(buffer);
}
// Undefined or non-finite host poses, velocities and views become neutral values.
using venture::xr::sanitize;
using venture::xr::sanitize_views;
void cancel_object_haptics(const ObjectKey&);
template <class H> void forget_handle(H h) { forget_object({handle_type<H>(), key(h)}); }
template <class H> void cancel_handle_haptics(H h) { cancel_object_haptics({handle_type<H>(), key(h)}); }
// ignore_unenabled: skip nodes of extensions the guest did not enable (OpenXR
// §2.9.7) for chains that are inspected locally and never forwarded raw.
XrResult validate_chain(const void *next, bool host_only = true,
                        XrStructureType parent = XR_STRUCTURE_TYPE_MAX_ENUM,
                        bool ignore_unenabled = false);
bool extends_structure(const StructureInfo &, XrStructureType parent);
XrResult validate_struct(const void *, XrStructureType);
// Host-facing input copies: omit unknown/unenabled next nodes without changing
// guest memory or accidentally activating an extension enabled only by the host.
class InputChain {
 public:
  XrResult copy(const void* root, bool validate_parent = true);
  const void* head() const { return storage_.empty() ? nullptr : storage_.front().get(); }
 private:
  std::vector<std::unique_ptr<std::byte[]>> storage_;
};
bool enabled(std::string_view extension);
// Diagnostic prototype: native-rate presentation of legacy mobile composition
// inputs. This does not enable synthetic frames or half-rate application pacing.
bool full_rate_composition();
// The APK requires hand tracking: <uses-feature android:name="oculus.software.handtracking"> without
// android:required="false" (a hands-only app, such as Elixir).
bool hand_tracking_required();
std::map<std::string, std::uint32_t> capabilities();
GuestAddr command_thunk(std::string_view name);
XrResult refresh_rate(XrSession, float *);
VkFormat gl_to_vk(std::int64_t);
std::int64_t vk_to_gl(std::int64_t);
// The GL formats a GLES session lists for a host's Vulkan swapchain formats.
std::vector<std::int64_t> gles_swapchain_formats(const std::vector<std::int64_t>& host);
XrResult present_android_surfaces();
// The lowest layer over a see-through host's world, for a reconstruction
// opacity below 1: its host copies get A' = 1 - opacity * (1 - A), straight
// colour premultiplied by A when the host layer's unpremultiplied flag was dropped.
struct UnderlayAlpha {
  std::set<XrSwapchain> swapchains;
  float opacity = 1;
  bool premultiply = false;
  // Color key passthrough: the host copy is opaque, the key where coverage is low.
  std::optional<std::array<float, 3>> key;
};

// The desktop mirror's eye (xr/desktop_mirror.h): a projection layer's view,
// as the guest submitted it.
struct MirrorEye {
  XrSwapchainSubImage sub{};
  XrFovf fov{};
};
// The first projection layer's view `eye` (0 left, 1 right; a mono projection's
// only view), if a layer is one.
std::optional<MirrorEye> mirror_eye(std::span<const XrCompositionLayerBaseHeader* const> layers, std::uint32_t eye);
// Venture's foveation (gfx/foveation_vulkan.h): a Vulkan chain that may hold
// eyes gets a foveation map, and each frame's projection views fill it.
void register_foveation(const Swapchain& chain);
void forget_foveation(const Swapchain& chain);
void foveate_eye_views(std::span<const XrCompositionLayerBaseHeader* const> layers, XrTime time);
// Preserve the set's handle ordering for host allocation and release. A
// frame usually has just one shared array or two independent eye images.
class FrameSwapchains {
 public:
  explicit FrameSwapchains(std::pmr::memory_resource* resource = std::pmr::get_default_resource())
      : items_(resource) {}
  auto begin() const { return items_.begin(); }
  auto end() const { return items_.end(); }
  auto size() const { return items_.size(); }
  bool contains(XrSwapchain handle) const {
    return std::binary_search(begin(), end(), handle, std::less<>{});
  }
  void insert(XrSwapchain handle) {
    if (items_.empty()) items_.reserve(2);
    auto pos = std::lower_bound(begin(), end(), handle, std::less<>{});
    if (pos == end() || *pos != handle) items_.insert(pos, handle);
  }

 private:
  std::pmr::vector<XrSwapchain> items_;
};

// `eye_rects`: the largest projection-view rect this frame of each color chain
// a projection layer shows; a new host chain for one is sized to the eye size
// the game was told (xr/presentation.h eye_presentation_extent).
XrResult prepare_swapchains(const FrameSwapchains& submitted, bool force_opaque = false,
                            const UnderlayAlpha* underlay = nullptr, const MirrorEye* mirror = nullptr,
                            const std::map<XrSwapchain, VkExtent2D>* eye_rects = nullptr);
XrResult destroy_host_swapchain(Swapchain&);
// Gives the host the held images of the zero-copy chains prepare_swapchains
// presented directly; just before the frame goes to the host.
XrResult release_direct_images(const FrameSwapchains& submitted);
// The host chain a layer names for this guest chain this frame.
inline XrSwapchain presented_handle(const Swapchain& r) { return r.present_direct ? r.direct_handle : r.host_handle; }
// Zero-copy setting: on unless VENTURE_XR_ZERO_COPY=0, which keeps every chain private (copy).
bool zero_copy_enabled();
XrResult convert_color_image(Swapchain&, std::uint32_t index, XrColorSpaceFB, bool external_queue_held = false,
                             bool force_opaque = false, float underlay_opacity = 1, bool premultiply = false,
                             const std::array<float, 3>* key = nullptr);
namespace guest {
void forget_pcm_device_rates();
XrResult create_action_for_host(XrActionSet, const XrActionCreateInfo*, XrAction*);
XrResult create_swapchain(XrSession, const XrSwapchainCreateInfo*, XrSwapchain*, bool surface);
// XR_META_vulkan_swapchain_create_info flags as core usage bits; FEATURE_UNSUPPORTED otherwise.
XrResult vulkan_swapchain_flags(const XrVulkanSwapchainCreateInfoMETA& info, XrSwapchainUsageFlags& usage);
}
} // namespace venture::hle::openxr
