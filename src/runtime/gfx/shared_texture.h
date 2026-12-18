// GL textures holding SharedImage pictures (gfx/shared_image.h), for GLES
// consumers such as SurfaceTexture. ANGLE samples imported Vulkan images
// directly when possible. Otherwise copy to ANGLE storage on the GPU.
#pragma once

#include <memory>
#include <string>

#include "gfx/angle.h"

namespace venture::gfx {
struct SharedImage;

// Whether shared_image_texture can work: ANGLE shares the host device, the
// device imports shared images, and ANGLE exports texture images.
bool gl_imports_shared_images();

struct SharedTexture {
  GLuint texture = 0;                    // immutable RGBA8 storage, the picture's size
  EGLImageKHR image = EGL_NO_IMAGE_KHR;  // the texture's EGLImage sibling
  bool direct = false;                   // sampling the producer's allocation
};
// An external binding keeps borrowed Vulkan storage alive through the
// last GL use, even if the SurfaceTexture is released on another thread.
struct ExternalTexture;
std::shared_ptr<ExternalTexture> bind_external_texture(GLuint name);
void external_textures_deleted(GLsizei n, const GLuint* names);
void attach_external_image(const std::shared_ptr<ExternalTexture>& binding, EGLImageKHR image);

// For copied pictures retain only the EGLImage between updates. A GL texture name belongs to
// the caller's share group and cannot be deleted by an arbitrary release
// thread. An EGLImage can, and keeps the underlying allocation alive.
struct SharedTextureStorage;
// On success the caller deletes out->texture and storage or binding owns out->image.
// GL_TEXTURE_BINDING_2D is preserved.
bool shared_image_texture(const std::shared_ptr<const SharedImage>& picture,
                          const std::shared_ptr<ExternalTexture>& binding,
                          std::shared_ptr<SharedTextureStorage>& storage, SharedTexture* out, std::string* error);

// Copy the current GL read framebuffer into an exportable RGBA8 allocation.
// The pool lives with the EGL window. A published frame may outlive it.
struct FramebufferPool;
std::shared_ptr<const SharedImage> share_framebuffer(std::shared_ptr<FramebufferPool>& pool,
                                                    std::uint32_t width, std::uint32_t height);

}  // namespace venture::gfx
