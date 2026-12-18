// Optional Linux video acceleration for devices without the required Vulkan
// Video profile. FFmpeg owns the display and DRM fd. Use its frame mapper for
// DMA-BUF imports and keep a normal hardware download as the fallback.
#pragma once
#include "media/ffmpeg_api.h"
#include "media/vulkan_video.h"
#include "common/log.h"
#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <algorithm>
#include <string>
#include <vector>

extern "C" {
#include <libavutil/hwcontext_vaapi.h>
#include <libavutil/hwcontext_vulkan.h>
}

namespace venture::media::vulkan_video::vaapi {

inline bool enabled(AVVulkanDeviceContext* vk, std::string_view name) {
  for (int i = 0; i < vk->nb_enabled_dev_extensions; ++i)
    if (name == vk->enabled_dev_extensions[i]) return true;
  return false;
}

// Only select an explicit node if it belongs to the graphics adapter.
// Older Vulkan drivers may lack DRM identification. With those drivers
// FFmpeg can still choose a VA display for readback, without direct import.
inline std::string render_node(AVVulkanDeviceContext* vk) {
  if (!vk || !enabled(vk, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME)) return {};
  auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
      vk->get_proc_addr(vk->inst, "vkGetPhysicalDeviceProperties2"));
  if (!get) return {};
  VkPhysicalDeviceDrmPropertiesEXT drm{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT};
  VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drm};
  get(vk->phys_dev, &props);
  if (!drm.hasRender) return {};
  std::string path = "/dev/dri/renderD" + std::to_string(drm.renderMinor);
  struct stat info{};
  if (stat(path.c_str(), &info) || !S_ISCHR(info.st_mode) ||
      major(info.st_rdev) != drm.renderMajor || minor(info.st_rdev) != drm.renderMinor) return {};
  return path;
}

// A display might offer encoding only, or lack individual codec profiles.
// Only advertise profiles with a variable length decoding entry point.
inline std::vector<VAProfile> decode_profiles(AVBufferRef* device) {
  auto* av = reinterpret_cast<AVHWDeviceContext*>(device->data);
  auto dpy = static_cast<AVVAAPIDeviceContext*>(av->hwctx)->display;
  void* lib = dlopen("libva.so.2", RTLD_LOCAL | RTLD_NOW);
  if (!lib) return {};
  struct Close { void* handle; ~Close() { dlclose(handle); } } close{lib};
  auto max_profiles = reinterpret_cast<decltype(&vaMaxNumProfiles)>(dlsym(lib, "vaMaxNumProfiles"));
  auto max_entries = reinterpret_cast<decltype(&vaMaxNumEntrypoints)>(dlsym(lib, "vaMaxNumEntrypoints"));
  auto query = reinterpret_cast<decltype(&vaQueryConfigProfiles)>(dlsym(lib, "vaQueryConfigProfiles"));
  auto entrypoints = reinterpret_cast<decltype(&vaQueryConfigEntrypoints)>(dlsym(lib, "vaQueryConfigEntrypoints"));
  if (!max_profiles || !max_entries || !query || !entrypoints) return {};
  int count = max_profiles(dpy), entries = max_entries(dpy);
  if (count <= 0 || count > 1024 || entries <= 0 || entries > 1024) return {};
  std::vector<VAProfile> profiles(count);
  std::vector<VAEntrypoint> available(entries);
  if (query(dpy, profiles.data(), &count) != VA_STATUS_SUCCESS || count < 0 || count > int(profiles.size())) return {};
  profiles.resize(count);
  std::erase_if(profiles, [&](VAProfile profile) {
    int n = entries;
    return entrypoints(dpy, profile, available.data(), &n) != VA_STATUS_SUCCESS || n < 1 || n > entries ||
           std::find(available.begin(), available.begin()+n, VAEntrypointVLD) == available.begin()+n;
  });
  return profiles;
}

inline bool supports(const std::vector<VAProfile>& profiles, AVCodecID codec) {
  auto has = [&](VAProfile profile) { return std::ranges::find(profiles, profile) != profiles.end(); };
  switch (codec) {
    case AV_CODEC_ID_H264: return has(VAProfileH264High) || has(VAProfileH264Main) || has(VAProfileH264ConstrainedBaseline);
    case AV_CODEC_ID_HEVC: return has(VAProfileHEVCMain) || has(VAProfileHEVCMain10);
    case AV_CODEC_ID_VP9: return has(VAProfileVP9Profile0) || has(VAProfileVP9Profile2);
    case AV_CODEC_ID_AV1: return has(VAProfileAV1Profile0);
    case AV_CODEC_ID_VP8: return has(VAProfileVP8Version0_3);
    case AV_CODEC_ID_MPEG2VIDEO: return has(VAProfileMPEG2Main) || has(VAProfileMPEG2Simple);
    case AV_CODEC_ID_MPEG4: return has(VAProfileMPEG4AdvancedSimple) || has(VAProfileMPEG4Simple);
    case AV_CODEC_ID_H263: return has(VAProfileH263Baseline);
    case AV_CODEC_ID_MJPEG: return has(VAProfileJPEGBaseline);
    case AV_CODEC_ID_VC1: case AV_CODEC_ID_WMV3:
      return has(VAProfileVC1Advanced) || has(VAProfileVC1Main) || has(VAProfileVC1Simple);
    default: return false;
  }
}

// Return a reference only for the render node explicitly selected when
// creating this VA display. A default display can belong to another GPU.
AVBufferRef* mapped_device(Library& library, const AVHWDeviceContext* source);

class Import {
 public:
  explicit Import(Library& lib) : library(lib) {}
  ~Import() { library.impl->av_buffer_unref(&pool); }
  Import(const Import&) = delete;
  Import& operator=(const Import&) = delete;

  AVFrame* map(AVFrame* src) {
    auto& a = *library.impl;
    if (unavailable || !src->hw_frames_ctx) return nullptr;
    const auto* from = reinterpret_cast<AVHWFramesContext*>(src->hw_frames_ctx->data);
    if (from->sw_format != AV_PIX_FMT_NV12 && from->sw_format != AV_PIX_FMT_P010) return nullptr;
    if (pool) {
      auto* frames = reinterpret_cast<AVHWFramesContext*>(pool->data);
      if (frames->width != src->width || frames->height != src->height || frames->sw_format != from->sw_format)
        a.av_buffer_unref(&pool);
    }
    if (!pool) {
      unavailable = true;
      auto* device = mapped_device(library, from->device_ctx);
      if (!device) return nullptr;
      auto* av = reinterpret_cast<AVHWDeviceContext*>(device->data);
      auto* vk = static_cast<AVVulkanDeviceContext*>(av->hwctx);
      if (enabled(vk, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME) &&
          enabled(vk, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME) &&
          enabled(vk, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME) && enabled(vk, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME))
        pool = a.av_hwframe_ctx_alloc(device);
      a.av_buffer_unref(&device);
      if (!pool) return nullptr;
      auto* frames = reinterpret_cast<AVHWFramesContext*>(pool->data);
      frames->format = AV_PIX_FMT_VULKAN;
      frames->sw_format = from->sw_format;
      frames->width = src->width;
      frames->height = src->height;
      auto* params = static_cast<AVVulkanFramesContext*>(frames->hwctx);
      params->flags = AV_VK_FRAME_FLAG_DISABLE_MULTIPLANE;
      params->usage = VK_IMAGE_USAGE_SAMPLED_BIT;
      if (a.av_hwframe_ctx_init(pool) < 0) return nullptr;
      unavailable = false;
    }
    AVFrame* frame = a.av_frame_alloc();
    if (!frame) return nullptr;
    frame->format = AV_PIX_FMT_VULKAN;
    frame->hw_frames_ctx = a.av_buffer_ref(pool);
    if (frame->hw_frames_ctx && a.av_hwframe_map(frame, src, AV_HWFRAME_MAP_READ | AV_HWFRAME_MAP_DIRECT) >= 0) {
      auto* image = reinterpret_cast<AVVkFrame*>(frame->data[0]);
      // A single multiplane import would need mutable format views. Only
      // sample the separate R and RG images exported by VA-API.
      if (image && image->img[0] && image->img[1] && !image->img[2]) return frame;
    }
    a.av_frame_free(&frame);
    unavailable = true;
    log::info("media", "VA-API DMA-BUF import unavailable, using hardware download");
    return nullptr;
  }

 private:
  Library& library;
  AVBufferRef* pool = nullptr;
  bool unavailable = false;
};

}  // namespace venture::media::vulkan_video::vaapi
