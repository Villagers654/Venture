#include "core/xr_call_trace.h"
#include "xr/menu_chord.h"
#include "xr/grip_toggle.h"
#include "hle/openxr/state.h"
#include "hle/openxr/passthrough.h"
#include "xr/haptic_sequence.h"
#include "xr/haptic_output.h"
#include "common/log.h"
#include "common/environment.h"
#include "common/quest_xr_surface.h"
#include "android/framework_bridge.h"
#include "core/process.h"
#include "common/android/manifest.h"
#include "java/jvm.h"
#include <algorithm>
#include <cstddef>
#include <cstring>

namespace venture::hle::openxr {
State &state() {
  static State s;
  return s;
}
bool enabled(std::string_view extension) {
  return state().enabled.contains(extension);
}
bool full_rate_composition() {
  // A64 has the mobile composition structure adapters and real full-rate
  // Vulkan resources. Desktop hosts can consume native depth and full-rate
  // color without mobile frame extrapolation. A32 needs its layout adapters
  // before it can offer the same contract.
  return process_config().isa() == GuestIsa::a64;
}
bool hand_tracking_required() {
  static const bool required = [] {
    const auto& apk = process_config().apk;
    if (apk.empty()) return false;
    try {
      const auto features = android::read_apk(apk).required_features;
      return std::ranges::find(features, "oculus.software.handtracking") != features.end();
    } catch (const std::exception& e) {
      log::warn("xr", "APK features unavailable: {}", e.what());
      return false;
    }
  }();
  return required;
}
void cancel_object_haptics(const ObjectKey& value) {
  if (!state().objects.contains(value)) return;
  if (value.first == "XrAction") {
    XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO, nullptr,
        reinterpret_cast<XrAction>(value.second), XR_NULL_PATH};
    venture::xr::cancel_sequence(session().handle, &info);
    venture::xr::clear_haptic_bindings(session().handle);
  }
  for (const auto &[child, record] : state().objects)
    if (record.parent == value.second && record.parent_type == value.first) cancel_object_haptics(child);
}
// Anchor bookkeeping lives with the state it changes, so every user of forget_object
// (fixtures without spatial.cpp too) links it.
void forget_spatial_anchor(XrSpace space) { state().anchors.erase(space); }
bool anchor_locatable(XrSpace space) {
  const auto found = state().anchors.find(space);
  return found == state().anchors.end() || found->second.locatable;
}
void forget_object(const ObjectKey& value) {
  if (value.first == "XrAction") {
    venture::xr::forget_menu_action(reinterpret_cast<XrAction>(value.second));
    venture::xr::forget_grip_action(reinterpret_cast<XrAction>(value.second));
  }
  else if (value.first == "XrActionSet") venture::xr::forget_menu_action_set(reinterpret_cast<XrActionSet>(value.second));
  else if (value.first == "XrSpace") forget_spatial_anchor(reinterpret_cast<XrSpace>(value.second));
  std::vector<ObjectKey> children;
  for (const auto &[h, o] : state().objects)
    if (o.parent == value.second && o.parent_type == value.first)
      children.push_back(h);
  for (const auto& child : children)
    forget_object(child);
  if (value.first == "XrAction" && state().objects.contains(value)) {
    auto action = reinterpret_cast<XrAction>(value.second);
    XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, action, XR_NULL_PATH};
    venture::xr::cancel_sequence(session().handle, &info);
    venture::xr::clear_haptic_bindings(session().handle);
    state().actions.erase(action);
  }
  state().objects.erase(value);
}
std::span<const CommandInfo> command_metadata() {
  static constexpr CommandInfo commands[]{
#define VENTURE_XR_COMMAND(name, ext, manual) {#name, ext, manual},
#include "hle/openxr/generated/commands.inc"
#undef VENTURE_XR_COMMAND
    {"xrCreateSwapchainAndroidSurfaceKHR", "XR_KHR_android_surface_swapchain", true},
  };
  return commands;
}
namespace {
constexpr StructureInfo structures[]{
#define VENTURE_XR_STRUCT(name, tag, ext, parents)                                                      \
  {#name, tag, sizeof(name), alignof(name), ext, parents},
#define VENTURE_XR_MEMBER(...)
#include "hle/openxr/generated/structures.inc"
#undef VENTURE_XR_MEMBER
#undef VENTURE_XR_STRUCT
};
// Preserve the registry's declaration order for metadata users. Keep an
// independent type index so chain walks need no allocations or lazy setup.
constexpr auto by_type = [] {
  std::array<std::pair<XrStructureType, std::size_t>, std::size(structures)> index{};
  for (std::size_t i = 0; i < index.size(); ++i)
    index[i] = {structures[i].type, i};
  std::sort(index.begin(), index.end());
  return index;
}();
const StructureInfo *find_structure(XrStructureType type) {
  auto it = std::lower_bound(by_type.begin(), by_type.end(), type,
                             [](const auto &entry, auto key) { return entry.first < key; });
  return it != by_type.end() && it->first == type ? &structures[it->second] : nullptr;
}
}  // namespace
std::span<const StructureInfo> structure_metadata() {
  return structures;
}
std::span<const MemberInfo> member_metadata() {
  static constexpr MemberInfo members[]{
#define VENTURE_XR_STRUCT(...)
#define VENTURE_XR_MEMBER(s, m, t, p, n) {#s, #m, offsetof(s, m), sizeof(s::m), t, p, n},
#include "hle/openxr/generated/structures.inc"
#undef VENTURE_XR_MEMBER
#undef VENTURE_XR_STRUCT
  };
  // xr_generate.py emits structures by name and members in declaration order.
  static_assert(std::is_sorted(std::begin(members), std::end(members),
      [](const auto &a, const auto &b) { return std::string_view(a.structure) < b.structure; }));
  return members;
}
namespace {
// Chains are usually one or two nodes long. Keep the existing 64-node
// limit and track addresses separately from accepted types, since even
// unknown or disabled nodes must count towards the limit and cycle check.
template <typename T>
class ChainSet {
 public:
  bool insert(T value) {
    if (count_ == std::size(entries_)) return false;
    auto end = entries_ + count_;
    if (std::find(entries_, end, value) != end) return false;
    entries_[count_++] = value;
    return true;
  }
 private:
  T entries_[64];
  std::size_t count_ = 0;
};
// Structures whose registry parentstruct is XrCompositionLayerBaseHeader begin
// with its members (type, next, layerFlags, space).
bool composition_layer(std::string_view structure) {
  static constexpr std::string_view header[]{"type", "next", "layerFlags", "space"};
  std::size_t i = 0;
  const auto members = member_metadata();
  auto first = std::lower_bound(members.begin(), members.end(), structure,
      [](const auto &m, auto key) { return std::string_view(m.structure) < key; });
  for (; first != members.end() && first->structure == structure; ++first) {
    const auto &m = *first;
    // XR_FB_passthrough has a documented registry erratum: flags is the
    // common header's layerFlags member, at the same offset.
    const std::string_view member(m.name);
    if (member != header[i] &&
        !(i == 2 && structure == "XrCompositionLayerPassthroughFB" && member == "flags")) return false;
    if (++i == std::size(header)) return true;
  }
  return false;
}
}  // namespace
bool extends_structure(const StructureInfo &child, XrStructureType parent) {
  if (parent == XR_STRUCTURE_TYPE_MAX_ENUM)
    return true;
  if (const auto *m = find_structure(parent)) {
    std::string_view list(child.extends), name(m->name);
    while (!list.empty()) {
      auto end = list.find(',');
      // structextends="XrCompositionLayerBaseHeader" (color scale/bias, image
      // layout, ...) extends every composition layer structure.
      if (list.substr(0, end) == name ||
          (list.substr(0, end) == "XrCompositionLayerBaseHeader" && composition_layer(name)))
        return true;
      if (end == list.npos)
        break;
      list.remove_prefix(end + 1);
    }
  }
  return false;
}
// Extensions whose structures Venture can apply without host support.
static bool applied_locally(std::string_view extension) {
  return extension == "XR_FB_composition_layer_image_layout" ||
         extension == "XR_KHR_composition_layer_color_scale_bias" ||
         (extension == "XR_FB_passthrough" && local_passthrough());
}
XrResult validate_chain(const void *next, bool host_only, XrStructureType parent,
                        bool ignore_unenabled) {
  if (!next) return XR_SUCCESS;
  ChainSet<const void *> seen;
  ChainSet<XrStructureType> types;
  for (auto p = static_cast<const XrBaseInStructure *>(next); p; p = p->next) {
    if (!seen.insert(p))
      return XR_ERROR_VALIDATION_FAILURE;
    const auto *metadata = find_structure(p->type);
    if (!metadata) {
      // OpenXR "Valid Usage for Structure Pointer Chains": runtimes ignore
      // unrecognized next structures. Read only their common header and let
      // the native runtime do the same. A standalone composition-layer
      // header (no parent) still requires a supported layout below.
      if (parent != XR_STRUCTURE_TYPE_MAX_ENUM) continue;
      log::warn("xr", "Untranslated structure type {}", int(p->type));
      return XR_ERROR_VALIDATION_FAILURE;
    }
    if (ignore_unenabled && *metadata->extension && !enabled(metadata->extension))
      continue;
    if (!types.insert(p->type) || !extends_structure(*metadata, parent)) {
      static unsigned reports = 0;
      if (reports++ < 8) log::warn("xr", "Invalid structure chain: {} under {}", metadata->name, int(parent));
      return XR_ERROR_VALIDATION_FAILURE;
    }
    if (*metadata->extension &&
        (!enabled(metadata->extension) ||
         (host_only && !host_xr().enabled_extensions.contains(metadata->extension) &&
          !applied_locally(metadata->extension) &&
          !(full_rate_composition() && std::string_view(metadata->extension) == "XR_FB_space_warp")))) {
      static unsigned reports = 0;
      if (reports++ < 8) log::warn("xr", "Structure {} requires {}: guest={} host={}", metadata->name,
          metadata->extension, enabled(metadata->extension), host_xr().enabled_extensions.contains(metadata->extension));
      return XR_ERROR_VALIDATION_FAILURE;
    }
  }
  return XR_SUCCESS;
}
XrResult validate_struct(const void *pointer, XrStructureType type) {
  auto p = static_cast<const XrBaseInStructure *>(pointer);
  if (!p || p->type != type)
    return XR_ERROR_VALIDATION_FAILURE;
  return p->next ? validate_chain(p->next, true, type) : XR_SUCCESS;
}
XrResult InputChain::copy(const void* root, bool validate_parent) {
  std::lock_guard lock(state().mutex);
  storage_.clear();
  if (!root) return XR_ERROR_VALIDATION_FAILURE;
  const auto parent = static_cast<const XrBaseInStructure*>(root)->type;
  ChainSet<const void*> seen;
  ChainSet<XrStructureType> types;
  XrBaseInStructure* previous = nullptr;
  for (auto p = static_cast<const XrBaseInStructure*>(root); p; p = p->next) {
    if (!seen.insert(p)) return XR_ERROR_VALIDATION_FAILURE;
    const auto* metadata = find_structure(p->type);
    // OpenXR 1.0 §2.9.7, Valid Usage for Structure Pointer Chains:
    // runtimes must ignore unknown and unenabled extension nodes in next.
    // https://registry.khronos.org/OpenXR/specs/1.0-khr/html/xrspec.html#valid-usage-for-structure-pointer-chains
    if (p != root && (!metadata || (*metadata->extension && !enabled(metadata->extension)))) {
      static std::set<XrStructureType> reported;
      if (reported.insert(p->type).second)
        log::info("xr", "Ignoring unknown or unenabled next-chain type {}", int(p->type));
      continue;
    }
    if (!metadata || !types.insert(p->type) ||
        (p != root && validate_parent && !extends_structure(*metadata, parent)))
      return XR_ERROR_VALIDATION_FAILURE;
    if (p != root && *metadata->extension &&
        !host_xr().enabled_extensions.contains(metadata->extension) && !applied_locally(metadata->extension)) {
      log::warn("xr", "Host cannot forward enabled next-chain extension {}", metadata->extension);
      return XR_ERROR_FEATURE_UNSUPPORTED;
    }
    auto bytes = std::make_unique<std::byte[]>(metadata->size);
    std::memcpy(bytes.get(), p, metadata->size);
    auto* node = reinterpret_cast<XrBaseInStructure*>(bytes.get());
    node->next = nullptr;
    if (previous) previous->next = node;
    previous = node;
    storage_.push_back(std::move(bytes));
  }
  return XR_SUCCESS;
}
// The shared table carries plain numbers; keep them the pinned headers' versions.
static_assert(quest_xr::find("XR_FB_spatial_entity")->version == XR_FB_spatial_entity_SPEC_VERSION);
static_assert(quest_xr::find("XR_FB_spatial_entity_query")->version == XR_FB_spatial_entity_query_SPEC_VERSION);
static_assert(quest_xr::find("XR_FB_spatial_entity_storage")->version == XR_FB_spatial_entity_storage_SPEC_VERSION);
static_assert(quest_xr::find("XR_FB_scene")->version == XR_FB_scene_SPEC_VERSION);
static_assert(quest_xr::find("XR_FB_scene_capture")->version == XR_FB_scene_capture_SPEC_VERSION);
static_assert(quest_xr::find("XR_FB_spatial_entity_container")->version ==
              XR_FB_spatial_entity_container_SPEC_VERSION);
static_assert(quest_xr::find("XR_EXT_performance_settings")->version == XR_EXT_performance_settings_SPEC_VERSION);
static_assert(quest_xr::find("XR_META_performance_metrics")->version == XR_META_performance_metrics_SPEC_VERSION);
static_assert(quest_xr::find("XR_META_spatial_entity_discovery")->version ==
              XR_META_spatial_entity_discovery_SPEC_VERSION);
static_assert(quest_xr::find("XR_META_spatial_entity_mesh")->version == XR_META_spatial_entity_mesh_SPEC_VERSION);
static_assert(quest_xr::find("XR_EXT_debug_utils")->version == XR_EXT_debug_utils_SPEC_VERSION);
std::map<std::string, std::uint32_t> capabilities() {
  // What Venture answers itself (common/quest_xr_surface.h); host versions
  // replace these below where the host enables the same extension.
  std::map<std::string, std::uint32_t> result;
  const bool a64 = process_config().isa() == GuestIsa::a64;
  for (const auto &extension : quest_xr::kExtensions)
    if (extension.isa == quest_xr::Isa::any || a64)
      result.emplace(extension.name, extension.version);
  // The desktop compositor can sample all six faces and apply per-layer
  // colour transforms even when the host runtime cannot. Native Android
  // runtimes do their own composition, so keep these out of the shim list.
  result["XR_KHR_composition_layer_cube"] = XR_KHR_composition_layer_cube_SPEC_VERSION;
  result["XR_KHR_composition_layer_color_scale_bias"] = XR_KHR_composition_layer_color_scale_bias_SPEC_VERSION;
  if (xr_images())
    result["XR_KHR_opengl_es_enable"] = 10;
  if (process_config().isa() == GuestIsa::a64 && java::host_vm() && android::surface_bridge().to_surface) {
    result["XR_KHR_android_surface_swapchain"] = 4;
    // Meta Spatial SDK requires it. Its one structure only picks the producer's
    // queueing mode; Venture's consumer takes every buffer and shows the newest
    // either way, and create_swapchain skips the node like any Android structure.
    result["XR_FB_android_surface_swapchain_create"] = 1;
  }
  const auto &host = host_xr();
  for (const auto &[name, version] : host.available_extensions) {
    if (!host.enabled_extensions.contains(name))
      continue;
    if (name == "XR_KHR_win32_convert_performance_counter_time" ||
        name == "XR_KHR_convert_timespec_time") {
      result["XR_KHR_convert_timespec_time"] = 1;
      continue;
    }
    result[name] = version;
  }
  // Extensions with pointer layouts still requiring A32 adapters stay hidden.
  if (process_config().isa() == GuestIsa::a32) {
    result.erase("XR_META_recommended_layer_resolution");
    result.erase("XR_META_headset_id");
    result.erase("XR_META_vulkan_swapchain_create_info");
    // Record-pointer commands require A32 layout adapters. VrApi's buffered
    // path has those adapters; the OpenXR extension structs do not yet.
    result.erase("XR_FB_haptic_pcm");
    result.erase("XR_FB_haptic_amplitude_envelope");
    result.erase("XR_FB_space_warp");
  }
  // Keep the upstream compatibility declaration even without a backend:
  // required-extension games can query unsupported properties and run in VR.
  result["XR_FB_passthrough"] = XR_FB_passthrough_SPEC_VERSION;
  // Colour LUTs are kept as tables and forwarded to a host that has them;
  // their creation data holds a pointer the A32 adapter does not translate.
  if (process_config().isa() == GuestIsa::a64)
    result["XR_META_passthrough_color_lut"] = XR_META_passthrough_color_lut_SPEC_VERSION;
  // A host-side target for guest XR_FB_passthrough (passthrough.cpp); Quest has no HTC extension.
  result.erase("XR_HTC_passthrough");
  if (process_config().isa() == GuestIsa::a32)
    result.erase("XR_FB_triangle_mesh");
  if (result.contains("XR_FB_swapchain_update_state")) {
    result["XR_FB_swapchain_update_state_vulkan"] = 1;
    result["XR_FB_swapchain_update_state_opengl_es"] = 1;
  } else {
    result.erase("XR_FB_swapchain_update_state_vulkan");
    result.erase("XR_FB_swapchain_update_state_opengl_es");
  }
  // The A64 adapter accepts mobile motion/depth inputs and presents the real
  // application frames at the native host cadence. Required mobile interfaces
  // must remain negotiable even when the host uses full-rate composition.
  // Vulkan density-map output is not implemented by this bridge: no placeholder
  // image may stand in for a host-owned fragment-density-map attachment.
  result.erase("XR_FB_foveation_vulkan");
  if (full_rate_composition()) {
    result["XR_FB_space_warp"] = 2;
    result["XR_FB_foveation_vulkan"] = 1;
  }
  if (result.contains("XR_EXT_hand_tracking")) {
    // A host without it keeps its default range (hands.cpp xrLocateHandJointsEXT).
    result.emplace("XR_EXT_hand_joints_motion_range", 1);
    // A host without it reports what a Quest reports (hands.cpp).
    result.emplace("XR_EXT_hand_tracking_data_source", 1);
    result["XR_FB_hand_tracking_aim"] = 2;
    result["XR_FB_hand_tracking_capsules"] = 3;
    result["XR_FB_hand_tracking_mesh"] = 3;
  }
  return result;
}
namespace guest {
#include "hle/openxr/generated/forward.inc"
} // namespace guest
} // namespace venture::hle::openxr
