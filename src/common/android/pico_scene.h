#pragma once

#include "common/quest_xr_surface.h"

#include <array>
#include <string_view>

namespace venture::pico_scene {
inline constexpr auto permission = "com.picovr.permission.SPATIAL_DATA";
inline constexpr std::array required{"XR_EXT_future", "XR_BD_spatial_sensing", "XR_BD_spatial_scene"};
inline constexpr auto mesh = "XR_META_spatial_entity_mesh";
inline constexpr auto mesh_provider = "XR_BD_spatial_mesh";
// Added to the game's own layer manifest only when its runtime can supply
// a scene and its original manifest asked for scene access.
inline constexpr std::array extensions{*quest_xr::find("XR_FB_scene"), *quest_xr::find("XR_FB_scene_capture"),
                                       *quest_xr::find("XR_FB_spatial_entity_container"), *quest_xr::find(mesh)};

template <typename Has>
bool supported(Has has) {
  for (const char* name : required)
    if (!has(name)) return false;
  // A device that already serves Meta's spatial entities owns its spaces.
  // Do not mix its handles with ones returned by the layer's query APIs.
  for (const char* name : {"XR_FB_spatial_entity", "XR_FB_spatial_entity_query", "XR_META_spatial_entity_discovery",
                           "XR_FB_spatial_entity_storage", "XR_FB_scene", "XR_FB_scene_capture",
                           "XR_FB_spatial_entity_container", mesh})
    if (has(name)) return false;
  return true;
}
}  // namespace venture::pico_scene
