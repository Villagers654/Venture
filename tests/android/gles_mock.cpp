// SPDX-License-Identifier: GPL-3.0-or-later
// Android's non-Vulkan backend for the test runtime. Reuse the existing
// opaque image slots. No display, compositor, HMD or tracking service.
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include "d3d11.h"
#include "capture.h"
#include <algorithm>
#include <openxr/openxr_platform.h>

namespace mock::d3d11 {
static bool gles = false;
bool available() { return false; }
bool active() { return gles; }
bool bind(const void* next, XrResult* result) {
  auto* binding = static_cast<const XrBaseInStructure*>(next);
  if (!binding || binding->type != XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR) return false;
  gles = true;
  *result = XR_SUCCESS;
  return true;
}
void unbind() { gles = false; }
XrResult requirements(XrInstance, XrSystemId, void* out) {
  if (!out) return XR_ERROR_VALIDATION_FAILURE;
  auto* limits = static_cast<XrGraphicsRequirementsOpenGLESKHR*>(out);
  limits->minApiVersionSupported = XR_MAKE_VERSION(3, 0, 0);
  limits->maxApiVersionSupported = XR_MAKE_VERSION(3, 2, 0);
  return XR_SUCCESS;
}
std::vector<std::int64_t> formats() {
  return {GL_RGBA8, GL_SRGB8_ALPHA8, GL_RGBA16F, GL_RGB10_A2, GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT24,
          GL_DEPTH24_STENCIL8, GL_DEPTH_COMPONENT32F};
}
void destroy_images(std::vector<void*>& images) {
  for (auto image : images) {
    GLuint id = static_cast<GLuint>(reinterpret_cast<std::uintptr_t>(image));
    glDeleteTextures(1, &id);
  }
  images.clear();
}
XrResult create_images(const XrSwapchainCreateInfo& info, int count, std::vector<void*>& images) {
  const bool cube = info.faceCount == 6;
  if (eglGetCurrentContext() == EGL_NO_CONTEXT || info.sampleCount != 1 ||
      (!cube && info.faceCount != 1) || (cube && info.arraySize != 1))
    return XR_ERROR_FEATURE_UNSUPPORTED;
  if (!info.arraySize || (cube && info.width != info.height)) return XR_ERROR_VALIDATION_FAILURE;
  const bool array = info.arraySize > 1;
  const GLenum target = cube ? GL_TEXTURE_CUBE_MAP : array ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
  GLint saved;
  glGetIntegerv(cube ? GL_TEXTURE_BINDING_CUBE_MAP : array ? GL_TEXTURE_BINDING_2D_ARRAY : GL_TEXTURE_BINDING_2D,
                &saved);
  for (int n = 0; n < count; ++n) {
    GLuint id = 0;
    glGenTextures(1, &id);
    glBindTexture(target, id);
    images.push_back(reinterpret_cast<void*>(static_cast<std::uintptr_t>(id)));
    if (array) glTexStorage3D(target, info.mipCount, info.format, info.width, info.height, info.arraySize);
    else glTexStorage2D(target, info.mipCount, info.format, info.width, info.height);
    // The game's context may have an outstanding, unrelated GL error.
    // Test the storage on the new texture without consuming that error.
    GLint allocated = GL_FALSE;
    glGetTexParameteriv(target, GL_TEXTURE_IMMUTABLE_FORMAT, &allocated);
    if (!id || allocated != GL_TRUE) {
      destroy_images(images);
      glBindTexture(target, saved);
      return XR_ERROR_RUNTIME_FAILURE;
    }
  }
  glBindTexture(target, saved);
  return XR_SUCCESS;
}
XrResult enumerate_images(const std::vector<void*>& images, XrSwapchainImageBaseHeader* out) {
  auto* gl = reinterpret_cast<XrSwapchainImageOpenGLESKHR*>(out);
  for (std::size_t i = 0; i < images.size(); ++i) {
    if (gl[i].type != XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR) return XR_ERROR_VALIDATION_FAILURE;
    gl[i].image = static_cast<GLuint>(reinterpret_cast<std::uintptr_t>(images[i]));
  }
  return XR_SUCCESS;
}
void fence_frame(std::uint32_t) { glFlush(); }
std::uint64_t due(std::uint32_t) { return 0; }
std::int64_t wait(std::uint64_t, std::uint64_t) { return 0; }
static bool read_pixels(void* image, const XrSwapchainCreateInfo& info, const XrSwapchainSubImage& sub,
                        GLubyte* pixels) {
  const auto [width, height] = sub.imageRect.extent;
  GLint saved, pack, row, skip_rows, skip_pixels, buffer;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &saved);
  glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
  glGetIntegerv(GL_PACK_ROW_LENGTH, &row);
  glGetIntegerv(GL_PACK_SKIP_ROWS, &skip_rows);
  glGetIntegerv(GL_PACK_SKIP_PIXELS, &skip_pixels);
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &buffer);
  GLuint fb;
  glGenFramebuffers(1, &fb);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
  const GLuint texture = static_cast<GLuint>(reinterpret_cast<std::uintptr_t>(image));
  if (info.faceCount == 6)
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_CUBE_MAP_POSITIVE_X + sub.imageArrayIndex, texture, 0);
  else if (info.arraySize > 1)
    glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture, 0, sub.imageArrayIndex);
  else
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glPixelStorei(GL_PACK_ROW_LENGTH, 0);
  glPixelStorei(GL_PACK_SKIP_ROWS, 0);
  glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
  const bool complete = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  if (complete)
    glReadPixels(sub.imageRect.offset.x, sub.imageRect.offset.y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, saved);
  glDeleteFramebuffers(1, &fb);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
  glPixelStorei(GL_PACK_ALIGNMENT, pack);
  glPixelStorei(GL_PACK_ROW_LENGTH, row);
  glPixelStorei(GL_PACK_SKIP_ROWS, skip_rows);
  glPixelStorei(GL_PACK_SKIP_PIXELS, skip_pixels);
  return complete && glGetError() == GL_NO_ERROR;
}
void log_eye_pixel(void* image, const XrSwapchainCreateInfo& info, XrSwapchainSubImage sub,
                   std::uint32_t frame, std::uint32_t eye) {
  sub.imageRect.offset.x += sub.imageRect.extent.width / 2;
  sub.imageRect.offset.y += sub.imageRect.extent.height / 2;
  sub.imageRect.extent = {1, 1};
  GLubyte pixel[4]{};
  if (read_pixels(image, info, sub, pixel))
    __android_log_print(ANDROID_LOG_INFO, "VentureQuestLayer", "Test eye pixel frame=%u eye=%u rgba=%u,%u,%u,%u",
                        frame, eye, pixel[0], pixel[1], pixel[2], pixel[3]);
}
void capture(void* image, const XrSwapchainCreateInfo& info, const XrSwapchainSubImage& sub,
             const std::filesystem::path& path) {
  const auto [width, height] = sub.imageRect.extent;
  std::vector<unsigned char> pixels(std::size_t(width) * height * 4);
  if (!read_pixels(image, info, sub, pixels.data())) return;
  const auto stride = width * 4;
  for (int i = 0; i < height / 2; ++i)
    std::swap_ranges(pixels.begin() + stride * i, pixels.begin() + stride * (i + 1),
                     pixels.begin() + stride * (height - i - 1));
  venture::xr::write_eye(path, width, height, pixels, {{0, 0}, {width, height}});
}
bool content_hash_enabled() { return false; }
ContentSample sample_content(void*, const XrSwapchainCreateInfo&, const XrSwapchainSubImage&, const SignatureWindow&,
                             std::uint32_t) { return {}; }
}  // namespace mock::d3d11
