// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <openxr/openxr.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>

// Shared by the PC runtime and native Android layer. No allocation or
// runtime call on the frame loop. The caller validates its own handles.
namespace venture::xr {
struct LayerBudget {
  std::uint32_t width{}, height{}, max_width{}, max_height{};
};

struct LayerResolution {
  XrSwapchain images[2]{};
  unsigned count = 0;
  float aspect = 0;
  bool unbounded = false;
  std::uint32_t limit_width = UINT32_MAX, limit_height = UINT32_MAX;

  XrResult inspect(const XrCompositionLayerBaseHeader* layer) {
    switch (layer->type) {
      case XR_TYPE_COMPOSITION_LAYER_PROJECTION: {
        const auto* projection = reinterpret_cast<const XrCompositionLayerProjection*>(layer);
        if (projection->viewCount != 2 || !projection->views) return XR_ERROR_VALIDATION_FAILURE;
        for (std::uint32_t i = 0; i < projection->viewCount; ++i) {
          if (projection->views[i].type != XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW)
            return XR_ERROR_VALIDATION_FAILURE;
          images[count++] = projection->views[i].subImage.swapchain;
        }
        break;
      }
      case XR_TYPE_COMPOSITION_LAYER_QUAD: {
        const auto* quad = reinterpret_cast<const XrCompositionLayerQuad*>(layer);
        if (!(quad->size.width > 0) || !(quad->size.height > 0) ||
            !std::isfinite(quad->size.width) || !std::isfinite(quad->size.height))
          return XR_ERROR_VALIDATION_FAILURE;
        aspect = quad->size.width / quad->size.height;
        if (!(aspect > 0) || !std::isfinite(aspect)) return XR_ERROR_VALIDATION_FAILURE;
        images[count++] = quad->subImage.swapchain;
        break;
      }
      case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR: {
        const auto* cylinder = reinterpret_cast<const XrCompositionLayerCylinderKHR*>(layer);
        aspect = cylinder->aspectRatio;
        if (!(aspect > 0) || !std::isfinite(aspect)) return XR_ERROR_VALIDATION_FAILURE;
        images[count++] = cylinder->subImage.swapchain;
        break;
      }
      case XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR:
        images[count++] = reinterpret_cast<const XrCompositionLayerEquirectKHR*>(layer)->subImage.swapchain;
        aspect = 2;
        break;
      case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR: {
        const auto* sphere = reinterpret_cast<const XrCompositionLayerEquirect2KHR*>(layer);
        aspect = sphere->centralHorizontalAngle / (sphere->upperVerticalAngle - sphere->lowerVerticalAngle);
        if (!(aspect > 0) || !std::isfinite(aspect)) return XR_ERROR_VALIDATION_FAILURE;
        images[count++] = sphere->subImage.swapchain;
        break;
      }
      case XR_TYPE_COMPOSITION_LAYER_CUBE_KHR:
        images[count++] = reinterpret_cast<const XrCompositionLayerCubeKHR*>(layer)->swapchain;
        aspect = 1;
        break;
      default: break;  // No recommendation for unknown layer types.
    }
    return XR_SUCCESS;
  }

  std::span<const XrSwapchain> swapchains() const { return {images, count}; }
  void constrain(std::uint32_t width, std::uint32_t height) {
    limit_width = std::min(limit_width, width);
    limit_height = std::min(limit_height, height);
  }

  // A null swapchain in any view asks for allocation sizing. Otherwise
  // fit every existing swapchain, including asymmetric stereo pairs.
  void recommend(const LayerBudget& budget, XrRecommendedLayerResolutionMETA* out) {
    std::uint32_t width = budget.width, height = budget.height;
    // A zero maximum is no limit (the Oculus PC runtime reports 0x0).
    if (unbounded) {
      limit_width = budget.max_width ? budget.max_width : UINT32_MAX;
      limit_height = budget.max_height ? budget.max_height : UINT32_MAX;
    }
    if (!count || !width || !height) {
      out->isValid = XR_FALSE;
      out->recommendedImageDimensions = {0, 0};
      return;
    }
    limit_width = std::min(limit_width, std::uint32_t(INT32_MAX));
    limit_height = std::min(limit_height, std::uint32_t(INT32_MAX));
    if (aspect) {
      // Preserve the per-eye pixel budget and the layer's aspect ratio.
      const double pixels = double(width) * height;
      const auto desired_width = std::sqrt(pixels * aspect);
      const auto desired_height = std::sqrt(pixels / aspect);
      const auto scale = std::min({1.0, limit_width / desired_width, limit_height / desired_height});
      width = std::uint32_t(std::floor(desired_width * scale));
      height = std::uint32_t(std::floor(desired_height * scale));
    }
    width = std::min(width, limit_width);
    height = std::min(height, limit_height);
    out->isValid = width && height ? XR_TRUE : XR_FALSE;
    out->recommendedImageDimensions = out->isValid ? XrExtent2Di{std::int32_t(width), std::int32_t(height)}
                                                  : XrExtent2Di{0, 0};
  }
};
}  // namespace venture::xr
