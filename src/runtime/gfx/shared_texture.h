// GL textures holding SharedImage pictures (gfx/shared_image.h), for GLES
// consumers such as SurfaceTexture: ANGLE runs on Venture's host device, which
// imports the picture's memory and copies it into the texture's VkImage on the
// GPU. No pixels pass through system memory.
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
};
// Retain only the EGLImage between updates. A GL texture name belongs to
// the caller's share group and cannot be deleted by an arbitrary release
// thread. An EGLImage can, and keeps the underlying allocation alive.
struct SharedTextureStorage;
// On success the caller deletes out->texture and storage owns out->image.
// GL_TEXTURE_BINDING_2D is preserved.
bool shared_image_texture(const std::shared_ptr<const SharedImage>& picture,
                          std::shared_ptr<SharedTextureStorage>& storage, SharedTexture* out, std::string* error);

// Copy the current GL read framebuffer into an exportable RGBA8 allocation.
// The pool lives with the EGL window. A published frame may outlive it.
struct FramebufferPool;
std::shared_ptr<const SharedImage> share_framebuffer(std::shared_ptr<FramebufferPool>& pool,
                                                    std::uint32_t width, std::uint32_t height);

}  // namespace venture::gfx
