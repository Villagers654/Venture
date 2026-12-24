// SPDX-License-Identifier: GPL-3.0-or-later
// VrApi texture swapchains inside a game on an Android headset: each is one
// OpenXR swapchain of the device's runtime. Dynamic GLES eye buffers have
// stable game textures: VrApi lets the game draw any slot, while OpenXR can
// return images in any order and only the acquired image may be written.
// Other chains expose the runtime images directly and keep one acquired.
//
// A layer whose rows run opposite to the API's (a flipped texture matrix) is
// shown from a second swapchain the slot is mirrored into, made when first
// needed: OpenXR image rects cannot flip.
//
// Vulkan slots rest in SHADER_READ_ONLY_OPTIMAL between frames, the layout
// VrApi's Vulkan games leave them in; the runtime gets them in
// COLOR_ATTACHMENT_OPTIMAL. The changes are recorded on the game's queue
// (vulkan.h), after its rendering.
#include <atomic>
#include "android_game/vrapi/platform_xr.h"

#include <GLES3/gl32.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

#include "android_game/vrapi/native.h"
#include "android_game/vrapi/vulkan.h"
#include "common/log.h"
#include "hle/vrapi/remote_emulation.h"
#include "hle/vrapi/submit.h"

namespace venture::hle::vrapi {
namespace {
constexpr VkImageLayout kResting = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
constexpr VkImageLayout kRuntime = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

// One runtime swapchain: its images (GL names or VkImages), the one acquired
// for the next write and the one shown (the last released).
struct Chain {
  XrSwapchain handle{};
  std::vector<std::uint64_t> images;
  std::int32_t acquired = -1, released = -1;
};
struct Native {
  bool vulkan = false;
  XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  GLint gl_minor = -1;  // ES 3.x minor version, or -1 without an ES 3 context
  GLuint program = 0;
  std::vector<bool> changed;  // app-supplied GL texture awaiting its size check
  std::vector<GLuint> gl_slots;  // owned even while the game supplies a replacement
  Chain colored;
  Chain slots;    // the game's
  Chain flipped;  // mirrored slots, made when a layer first needs them
};
std::map<TextureSwapChain *, Native> natives;  // state().mutex

std::uint32_t layer_count(const Ring &ring) { return ring.desc.layers * ring.desc.face_count; }

XrResult create_chain(const Native &n, Chain &chain) {
  auto r = ::xrCreateSwapchain(session().handle, &n.info, &chain.handle);
  if (XR_FAILED(r)) return r;
  std::uint32_t count = 0;
  ::xrEnumerateSwapchainImages(chain.handle, 0, &count, nullptr);
  if (n.vulkan) {
    std::vector<XrSwapchainImageVulkanKHR> images(count, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
    r = ::xrEnumerateSwapchainImages(chain.handle, count, &count,
                                     reinterpret_cast<XrSwapchainImageBaseHeader *>(images.data()));
    for (const auto &image : images) chain.images.push_back(reinterpret_cast<std::uint64_t>(image.image));
  } else {
    std::vector<XrSwapchainImageOpenGLESKHR> images(count, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
    r = ::xrEnumerateSwapchainImages(chain.handle, count, &count,
                                     reinterpret_cast<XrSwapchainImageBaseHeader *>(images.data()));
    for (const auto &image : images) chain.images.push_back(image.image);
  }
  if (XR_FAILED(r) || chain.images.empty()) {
    ::xrDestroySwapchain(chain.handle);
    chain = {};
    return XR_FAILED(r) ? r : XR_ERROR_RUNTIME_FAILURE;
  }
  return XR_SUCCESS;
}

VkImage vk_image(const Chain &chain, std::int32_t index) {
  return reinterpret_cast<VkImage>(chain.images[std::size_t(index)]);
}

// Acquires and waits the next image. The game's own slots then move to the
// layout it renders from.
XrResult acquire(const Ring &ring, const Native &n, Chain &chain) {
  XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
  std::uint32_t index = 0;
  auto r = ::xrAcquireSwapchainImage(chain.handle, &ai, &index);
  if (XR_FAILED(r)) return r;
  XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
  r = ::xrWaitSwapchainImage(chain.handle, &wi);
  if (XR_FAILED(r)) return r;
  chain.acquired = std::int32_t(index);
  if (n.vulkan && &chain == &n.slots) {
    const auto image = vk_image(chain, chain.acquired);
    return vrapi_native::vulkan::submit([&](VkCommandBuffer c) {
      vrapi_native::vulkan::barrier(c, image, layer_count(ring), kRuntime, kResting);
    });
  }
  return XR_SUCCESS;
}
XrResult release(Chain &chain) {
  XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
  auto r = ::xrReleaseSwapchainImage(chain.handle, &ri);
  if (XR_FAILED(r)) return r;
  chain.released = chain.acquired;
  chain.acquired = -1;
  return XR_SUCCESS;
}

GLenum gl_target(const Ring &ring) {
  return ring.desc.face_count == 6 ? GL_TEXTURE_CUBE_MAP : ring.desc.layers > 1 ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
}
GLint gles3_minor() {
  // Legacy VrApi games can still create ES 2 contexts, which have no
  // GL_MINOR_VERSION query, immutable storage or core framebuffer blit.
  const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
  if (!version || !std::string_view(version).starts_with("OpenGL ES 3.")) return -1;
  GLint minor = 0;
  glGetIntegerv(GL_MINOR_VERSION, &minor);
  return minor;
}
// A copy between runtime images can overwrite a different game slot, and
// the index just released need not be the slot the game submitted.
bool create_gl_slots(Native &n, std::size_t count) {
  const bool array = n.info.arraySize > 1;
  const GLenum target = array ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
  GLint saved = 0;
  glGetIntegerv(array ? GL_TEXTURE_BINDING_2D_ARRAY : GL_TEXTURE_BINDING_2D, &saved);
  n.gl_slots.resize(count);
  glGenTextures(GLsizei(count), n.gl_slots.data());
  bool valid = true;
  for (GLuint texture : n.gl_slots) {
    if (!texture) {
      valid = false;
      break;
    }
    glBindTexture(target, texture);
    if (array)
      glTexStorage3D(target, 1, GLenum(n.info.format), GLsizei(n.info.width), GLsizei(n.info.height),
                     GLsizei(n.info.arraySize));
    else
      glTexStorage2D(target, 1, GLenum(n.info.format), GLsizei(n.info.width), GLsizei(n.info.height));
    // ES 3.0 has immutable storage but no glGetTexLevelParameteriv.
    // Check the new object without consuming any pending game errors.
    GLint allocated = GL_FALSE;
    glGetTexParameteriv(target, GL_TEXTURE_IMMUTABLE_FORMAT, &allocated);
    if (allocated != GL_TRUE) {
      valid = false;
      break;
    }
  }
  glBindTexture(target, GLuint(saved));
  return valid;
}
void gl_attach(GLenum framebuffer, const Ring &ring, GLuint texture, std::uint32_t layer) {
  if (ring.desc.face_count == 6)
    glFramebufferTexture2D(framebuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer, texture, 0);
  else if (ring.desc.layers > 1)
    glFramebufferTextureLayer(framebuffer, GL_COLOR_ATTACHMENT0, texture, 0, GLint(layer));
  else
    glFramebufferTexture2D(framebuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
}
// Copy every eye before any per-eye blending. glCopyImageSubData is core
// only in ES 3.2. On earlier contexts a call can silently leave the previous
// frame in the runtime image. ES 3.0 framebuffer blits also handle mirroring.
XrResult copy_gl_slot(const Ring &ring, const Native &n, int slot, Chain &chain, bool flip) {
  if (n.gl_minor < 0) {
    if (auto r = release(chain); XR_FAILED(r)) return r;
    return XR_ERROR_FEATURE_UNSUPPORTED;
  }
  const GLuint from = ring.textures[std::size_t(slot)];
  const GLuint to = GLuint(chain.images[std::size_t(chain.acquired)]);
  const auto w = GLint(ring.desc.width), h = GLint(ring.desc.height);
  if (!flip && n.gl_minor >= 2) {
    glCopyImageSubData(from, gl_target(ring), 0, 0, 0, 0, to, gl_target(ring), 0, 0, 0, 0,
                       w, h, GLsizei(layer_count(ring)));
    return XR_SUCCESS;
  }
  GLint read = 0, draw = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST), discard = glIsEnabled(GL_RASTERIZER_DISCARD);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_RASTERIZER_DISCARD);
  GLuint framebuffers[2]{};
  glGenFramebuffers(2, framebuffers);  // framebuffers are not shared between contexts
  glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffers[0]);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffers[1]);
  bool valid = framebuffers[0] && framebuffers[1];
  for (std::uint32_t layer = 0; valid && layer < layer_count(ring); ++layer) {
    gl_attach(GL_READ_FRAMEBUFFER, ring, from, layer);
    gl_attach(GL_DRAW_FRAMEBUFFER, ring, to, layer);
    if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ||
        glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      valid = false;
      break;
    }
    glBlitFramebuffer(0, 0, w, h, 0, flip ? h : 0, w, flip ? 0 : h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read));
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(draw));
  glDeleteFramebuffers(2, framebuffers);
  if (scissor) glEnable(GL_SCISSOR_TEST);
  if (discard) glEnable(GL_RASTERIZER_DISCARD);
  if (valid) return XR_SUCCESS;
  if (auto r = release(chain); XR_FAILED(r)) return r;
  return XR_ERROR_RUNTIME_FAILURE;
}

void report_out_of_order() {
  static std::once_flag reported;
  std::call_once(reported, [] {
    log::warn("vrapi", "A swapchain slot was drawn out of the runtime's order; its frames are copied");
  });
}

// Shows `slot` from this frame on, from the game's chain.
XrResult present(const Ring &ring, Native &n, std::int32_t slot) {
  auto &chain = n.slots;
  const bool separate = !n.gl_slots.empty() || ring.adopted[std::size_t(slot)];
  if (!separate && slot == chain.released && slot != chain.acquired) return XR_SUCCESS;  // unchanged, still shown
  if (chain.acquired < 0) {
    if (auto r = acquire(ring, n, chain); XR_FAILED(r)) return r;
  }
  const auto target = chain.acquired;
  if (!separate && slot != target) report_out_of_order();
  if (n.vulkan) {
    const auto layers = layer_count(ring);
    const auto from = vk_image(chain, slot), to = vk_image(chain, target);
    auto r = vrapi_native::vulkan::submit([&](VkCommandBuffer c) {
      using namespace vrapi_native::vulkan;
      if (slot != target) {
        barrier(c, from, layers, kResting, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        barrier(c, to, layers, kResting, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        copy(c, from, to, ring.desc.width, ring.desc.height, layers, false);
        barrier(c, from, layers, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kResting);
        barrier(c, to, layers, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kRuntime);
      } else {
        barrier(c, to, layers, kResting, kRuntime);
      }
    });
    if (XR_FAILED(r)) return r;
  } else if (separate || slot != target) {
    if (auto r = copy_gl_slot(ring, n, slot, chain, false); XR_FAILED(r)) return r;
  }
  if (auto r = release(chain); XR_FAILED(r)) return r;
  if (!n.gl_slots.empty()) return XR_SUCCESS;
  return acquire(ring, n, chain);
}

// Shows `slot` mirrored, from the flipped chain.
XrResult present_flipped(const Ring &ring, Native &n, std::int32_t slot) {
  auto &chain = n.flipped;
  if (!chain.handle) {
    if (auto r = create_chain(n, chain); XR_FAILED(r)) return r;
    log::info("vrapi", "A layer's rows run opposite to the API's; its swapchain is shown mirrored");
  }
  if (chain.acquired < 0) {
    if (auto r = acquire(ring, n, chain); XR_FAILED(r)) return r;
  }
  if (n.vulkan) {
    const auto layers = layer_count(ring);
    const auto from = vk_image(n.slots, slot), to = vk_image(chain, chain.acquired);
    auto r = vrapi_native::vulkan::submit([&](VkCommandBuffer c) {
      using namespace vrapi_native::vulkan;
      barrier(c, from, layers, kResting, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      barrier(c, to, layers, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      copy(c, from, to, ring.desc.width, ring.desc.height, layers, true);
      barrier(c, from, layers, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kResting);
      barrier(c, to, layers, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kRuntime);
    });
    if (XR_FAILED(r)) return r;
  } else {
    if (auto r = copy_gl_slot(ring, n, slot, chain, true); XR_FAILED(r)) return r;
  }
  if (auto r = release(chain); XR_FAILED(r)) return r;
  return acquire(ring, n, chain);
}

// Blit first, then multiply destination channels by the constant blend
// color. Inverse-alpha projection layers use 1 - dst.a * scale.a.
GLuint color_program() {
  const char* vs = R"(#version 300 es
    void main() {
      vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
      gl_Position = vec4(2.0*p-1.0, 0.0, 1.0);
    })";
  const char* fs = R"(#version 300 es
    precision highp float;
    out vec4 color;
    void main() { color = vec4(1.0); })";
  GLuint program = glCreateProgram();
  for (auto type : {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER}) {
    GLuint shader = glCreateShader(type);
    const char* source = type == GL_VERTEX_SHADER ? vs : fs;
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    glAttachShader(program, shader);
    glDeleteShader(shader);
  }
  glLinkProgram(program);
  GLint ok = 0;
  glGetProgramiv(program, GL_LINK_STATUS, &ok);
  if (ok) return program;
  glDeleteProgram(program);
  return 0;
}

XrResult present_color(const Ring& ring, Native& n, int slot, bool flip, const LayerHeader& header) {
  if (n.gl_minor < 0) return XR_ERROR_FEATURE_UNSUPPORTED;
  const auto& scale = header.color_scale;
  for (float v : {scale.x, scale.y, scale.z, scale.w})
    if (!(v >= 0 && v <= 1)) return XR_ERROR_FEATURE_UNSUPPORTED;
  if (!n.program) n.program = color_program();
  if (!n.program) return XR_ERROR_RUNTIME_FAILURE;
  auto& chain = n.colored;
  if (!chain.handle) {
    if (auto r = create_chain(n, chain); XR_FAILED(r)) return r;
  }
  if (chain.acquired < 0) {
    if (auto r = acquire(ring, n, chain); XR_FAILED(r)) return r;
  }
  if (auto r = copy_gl_slot(ring, n, slot, chain, flip); XR_FAILED(r)) return r;
  constexpr GLenum caps[]{GL_SCISSOR_TEST, GL_RASTERIZER_DISCARD, GL_CULL_FACE, GL_DEPTH_TEST, GL_STENCIL_TEST,
                          GL_SAMPLE_ALPHA_TO_COVERAGE, GL_SAMPLE_COVERAGE, GL_BLEND, GL_DITHER};
  GLboolean enabled[std::size(caps)], mask[4];
  GLfloat color[4];
  GLint viewport[4], program, read, draw, src_rgb, dst_rgb, src_a, dst_a, eq_rgb, eq_a, vao;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
  glGetIntegerv(GL_CURRENT_PROGRAM, &program);
  glGetIntegerv(GL_VIEWPORT, viewport);
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  glGetFloatv(GL_BLEND_COLOR, color);
  glGetIntegerv(GL_BLEND_SRC_RGB, &src_rgb);
  glGetIntegerv(GL_BLEND_DST_RGB, &dst_rgb);
  glGetIntegerv(GL_BLEND_SRC_ALPHA, &src_a);
  glGetIntegerv(GL_BLEND_DST_ALPHA, &dst_a);
  glGetIntegerv(GL_BLEND_EQUATION_RGB, &eq_rgb);
  glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &eq_a);
  for (std::size_t i = 0; i < std::size(caps); ++i) {
    enabled[i] = glIsEnabled(caps[i]);
    glDisable(caps[i]);
  }
  glEnable(GL_BLEND);
  const bool inverse = header.src_blend == 5 && header.dst_blend == 2;
  glBlendColor(scale.x, scale.y, scale.z, scale.w);
  glBlendEquationSeparate(GL_FUNC_ADD, inverse ? GL_FUNC_SUBTRACT : GL_FUNC_ADD);
  glBlendFuncSeparate(GL_ZERO, GL_CONSTANT_COLOR, inverse ? GL_ONE : GL_ZERO, GL_CONSTANT_ALPHA);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glUseProgram(n.program);
  GLuint fb[2], temp;
  glGenVertexArrays(1, &temp);
  glBindVertexArray(temp);
  glGenFramebuffers(2, fb);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, fb[0]);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb[1]);
  const auto w = GLint(ring.desc.width), h = GLint(ring.desc.height);
  glViewport(0, 0, w, h);
  bool valid = true;
#ifdef VENTURE_TEST_XR_FALLBACKS
  static std::atomic<unsigned> diagnostic_frame{0};
  const bool sample_color = diagnostic_frame.fetch_add(1, std::memory_order_relaxed) % 300 == 0;
#endif
  for (std::uint32_t layer = 0; layer < layer_count(ring); ++layer) {
    gl_attach(GL_READ_FRAMEBUFFER, ring, ring.textures[std::size_t(slot)], layer);
    gl_attach(GL_DRAW_FRAMEBUFFER, ring, GLuint(chain.images[std::size_t(chain.acquired)]), layer);
    valid = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
            glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (!valid) break;
#ifdef VENTURE_TEST_XR_FALLBACKS
    // Sample the source before converting alpha. Record only whether the
    // center has any color to distinguish a black input from a failed copy.
    if (sample_color) {
      GLint pack, rows, pixels;
      glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
      glGetIntegerv(GL_PACK_SKIP_ROWS, &rows);
      glGetIntegerv(GL_PACK_SKIP_PIXELS, &pixels);
      glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      glPixelStorei(GL_PACK_SKIP_ROWS, 0);
      glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
      GLubyte pixel[4]{};
      glReadPixels(w / 2, h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
      glPixelStorei(GL_PACK_SKIP_ROWS, rows);
      glPixelStorei(GL_PACK_SKIP_PIXELS, pixels);
      glBindBuffer(GL_PIXEL_PACK_BUFFER, GLuint(pack));
      log::info("vrapi", "Test color copy input lit={} slot={} flip={} layer={}", (pixel[0] | pixel[1] | pixel[2]) != 0, slot, flip, layer);
    }
#endif
    glDrawArrays(GL_TRIANGLES, 0, 3);
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read));
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(draw));
  glDeleteFramebuffers(2, fb);
  glBindVertexArray(GLuint(vao));
  glDeleteVertexArrays(1, &temp);
  glUseProgram(GLuint(program));
  glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  glBlendColor(color[0], color[1], color[2], color[3]);
  glBlendEquationSeparate(GLenum(eq_rgb), GLenum(eq_a));
  glBlendFuncSeparate(GLenum(src_rgb), GLenum(dst_rgb), GLenum(src_a), GLenum(dst_a));
  for (std::size_t i = 0; i < std::size(caps); ++i)
    if (enabled[i]) glEnable(caps[i]); else glDisable(caps[i]);
  auto r = release(chain);
  return valid ? r : XR_ERROR_RUNTIME_FAILURE;
}

void destroy_chains(Native &n) {
  if (!n.gl_slots.empty()) glDeleteTextures(GLsizei(n.gl_slots.size()), n.gl_slots.data());
  if (n.program) glDeleteProgram(n.program);
  if (n.vulkan) vrapi_native::vulkan::wait_idle();
  for (auto *chain : {&n.slots, &n.flipped, &n.colored})
    if (chain->handle) ::xrDestroySwapchain(chain->handle), *chain = {};
}

// Unity's Gear VR provider first asks for a placeholder and later supplies
// the GL texture names that it actually renders. Query them on the render
// thread, since SetTextureSwapChainHandle need not have a current context.
// The runtime's images stay runtime-owned. Never delete a guest texture.
XrResult fit_guest_texture(Ring &ring, Native &n, std::size_t slot) {
  if (!ring.adopted[slot] || !n.changed[slot]) return XR_SUCCESS;
  const auto name = ring.textures[slot];
  if (!glIsTexture(name)) return XR_ERROR_HANDLE_INVALID;
  // ES 3.0 cannot query level dimensions. Use the declared size and
  // validate the attachments when blitting.
  if (n.gl_minor <= 0) {
    n.changed[slot] = false;
    return XR_SUCCESS;
  }
  const GLenum target = gl_target(ring);
  GLint saved = 0, w = 0, h = 0, layers = 1;
  glGetIntegerv(target == GL_TEXTURE_2D_ARRAY ? GL_TEXTURE_BINDING_2D_ARRAY : GL_TEXTURE_BINDING_2D, &saved);
  glBindTexture(target, name);
  glGetTexLevelParameteriv(target, 0, GL_TEXTURE_WIDTH, &w);
  glGetTexLevelParameteriv(target, 0, GL_TEXTURE_HEIGHT, &h);
  if (target == GL_TEXTURE_2D_ARRAY)
    glGetTexLevelParameteriv(target, 0, GL_TEXTURE_DEPTH, &layers);
  glBindTexture(target, GLuint(saved));
  if (w <= 0 || h <= 0 || layers != GLint(ring.desc.layers)) return XR_ERROR_SWAPCHAIN_RECT_INVALID;
  if (std::uint32_t(w) != n.info.width || std::uint32_t(h) != n.info.height) {
    Native next;
    next.info = n.info;
    next.gl_minor = n.gl_minor;
    next.info.width = std::uint32_t(w);
    next.info.height = std::uint32_t(h);
    next.info.mipCount = 1;
    next.changed = n.changed;
    if (auto r = create_chain(next, next.slots); XR_FAILED(r)) return r;
    // Game slot indices remain stable across a resize. A runtime may choose
    // a different image count at the new resolution.
    if (n.gl_slots.empty() ? next.slots.images.size() < ring.textures.size()
                           : !create_gl_slots(next, ring.textures.size())) {
      destroy_chains(next);
      return XR_ERROR_RUNTIME_FAILURE;
    }
    for (std::size_t i = 0; i < ring.textures.size(); ++i)
      if (!ring.adopted[i]) ring.textures[i] = next.gl_slots.empty() ? GLuint(next.slots.images[i]) : next.gl_slots[i];
    destroy_chains(n);
    n = std::move(next);
    ring.desc.width = n.info.width;
    ring.desc.height = n.info.height;
    ring.desc.mip_count = 1;
    log::info("vrapi", "Resized placeholder for the game's {}x{} eye texture", w, h);
  }
  n.changed[slot] = false;
  return XR_SUCCESS;
}

// One submission's images (hle/vrapi/submit.h): each ring shown once per
// frame and orientation.
class NativeImages {
 public:
  NativeImages(const Submit &, const FenceMap *) {}
  XrResult ready() const { return XR_SUCCESS; }
  int begin_layer(const LayerHeader &header, const XrView *) {
    color_ = copy_projection_color(header) ? &header : nullptr;
#ifdef VENTURE_TEST_XR_FALLBACKS
    static std::atomic<unsigned> count{0};
    if (header.type == 1 && count++ % 300 == 0) {
      const auto& c = header.color_scale;
      log::info("vrapi", "Test projection blend={}/{} scale={},{},{},{} copied={}",
                header.src_blend, header.dst_blend, c.x, c.y, c.z, c.w, color_ != nullptr);
    }
#endif
    return 0;
  }
  XrResult image(TextureSwapChain *token, int slot, Rect rect, int eye, bool bottom_up, XrSwapchainSubImage &out) {
    // VrApi 1/2 are default/loader sentinel values, never rings.
    if (reinterpret_cast<std::uintptr_t>(token) <= 2) return XR_ERROR_FEATURE_UNSUPPORTED;
    auto it = state().rings.find(token);
    if (it == state().rings.end()) return XR_ERROR_HANDLE_INVALID;
    auto &ring = *it->second;
    auto &n = natives[token];
    if (slot < 0 || std::size_t(slot) >= ring.textures.size()) return XR_ERROR_INDEX_OUT_OF_RANGE;
    if (auto r = fit_guest_texture(ring, n, std::size_t(slot)); XR_FAILED(r)) return r;
    if (!std::isfinite(rect.x) || !std::isfinite(rect.y) || !std::isfinite(rect.width) ||
        !std::isfinite(rect.height) || rect.x < 0 || rect.y < 0 || rect.width <= 0 || rect.height <= 0 ||
        rect.x + rect.width > 1.00001f || rect.y + rect.height > 1.00001f)
      return XR_ERROR_SWAPCHAIN_RECT_INVALID;
    // GLES images keep memory row 0 at the bottom and Vulkan images at the
    // top, as each API's VrApi layers do; rows running the other way are
    // shown mirrored, which moves the rect.
    const bool flip = bottom_up == n.vulkan;
    const float y_start = flip ? 1 - rect.y - rect.height : rect.y;
    auto span = [](float begin, float size, std::uint32_t pixels) {
      const long first = std::clamp(std::lround(begin * float(pixels)), 0L, long(pixels) - 1);
      const long last = std::clamp(std::lround((begin + size) * float(pixels)), first + 1, long(pixels));
      return std::pair{int(first), int(last - first)};
    };
    const auto [x, width] = span(rect.x, rect.width, ring.desc.width);
    const auto [y, height] = span(std::max(0.0f, y_start), rect.height, ring.desc.height);
    if (color_) {
      if (auto [it, inserted] = colored_.emplace(token, color_); inserted) {
        if (auto r = present_color(ring, n, slot, flip, *color_); XR_FAILED(r)) return r;
      } else if (it->second != color_) {
        return XR_ERROR_FEATURE_UNSUPPORTED;
      }
    } else if (shown_.insert({token, flip}).second) {
      auto r = flip ? present_flipped(ring, n, slot) : present(ring, n, slot);
      if (XR_FAILED(r)) return r;
    }
    out.swapchain = color_ ? n.colored.handle : flip ? n.flipped.handle : n.slots.handle;
    out.imageArrayIndex = ring.desc.layers > 1 ? std::uint32_t(eye) : 0;
    out.imageRect = {{x, y}, {width, height}};
    return XR_SUCCESS;
  }
  DrawnLayers *drawn() { return nullptr; }
  XrResult gather(std::vector<const XrCompositionLayerBaseHeader *> &) { return XR_SUCCESS; }
  XrResult finish(std::vector<const XrCompositionLayerBaseHeader *> &) { return XR_SUCCESS; }
  XrResult completion(std::function<void()> &) { return XR_SUCCESS; }
  std::shared_ptr<const void> retained() const { return nullptr; }

 private:
  const LayerHeader* color_ = nullptr;
  std::map<TextureSwapChain*, const LayerHeader*> colored_;
  std::set<std::pair<TextureSwapChain *, bool>> shown_;
};

Native *native(TextureSwapChain *token) {
  auto it = natives.find(token);
  return it == natives.end() ? nullptr : &it->second;
}
}  // namespace

// The runtime's swapchains belong to the kept session; LeaveVrMode keeps them.
XrResult destroy_host_chains() { return XR_SUCCESS; }

namespace guest {
TextureSwapChain *vrapi_CreateTextureSwapChain4(const SwapChainCreate *ci) {
  std::lock_guard lock(state().mutex);
  if (!state().initialized || !ci) {
    failure("CreateTextureSwapChain4", not_initialized);
    return nullptr;
  }
  const auto normalized = normalized_swapchain_create(*ci);
  if (!valid_swapchain_create(normalized)) {
    failure("CreateTextureSwapChain4", invalid);
    return nullptr;
  }
  ci = &normalized;
  const bool vulkan = state().init.graphics_api == vulkan_api;
  if (vulkan && !vrapi_native::vulkan::bound()) {
    failure("CreateTextureSwapChain4 Vulkan device", not_initialized);
    return nullptr;
  }
  if (auto r = vrapi_native::ensure_session(); XR_FAILED(r)) {
    failure("CreateTextureSwapChain4 session", r);
    return nullptr;
  }
  std::lock_guard sl(session().mutex);
  Native n;
  n.vulkan = vulkan;
  // VrApi's GLES format is a GL internal format, its Vulkan one a VkFormat:
  // each is the runtime's format for that API.
  n.info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT |
                      XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
  n.info.format = ci->format;
  n.info.sampleCount = 1;
  n.info.width = std::uint32_t(ci->width);
  n.info.height = std::uint32_t(ci->height);
  n.info.faceCount = std::uint32_t(ci->faces);
  n.info.arraySize = std::uint32_t(ci->array_size);
  n.info.mipCount = std::uint32_t(ci->levels);
  auto ring = std::make_unique<Ring>();
  ring->desc = {ci->format, vulkan ? VkFormat(ci->format) : VK_FORMAT_UNDEFINED, n.info.width, n.info.height,
                n.info.arraySize, 1, n.info.mipCount, n.info.faceCount};
  if (auto r = create_chain(n, n.slots); XR_FAILED(r)) {
    log::warn("vrapi", "CreateTextureSwapChain4 failed: {} (format={:#x}, {}x{}, layers={}, levels={}, faces={})",
              int(r), ci->format, ci->width, ci->height, ci->array_size, ci->levels, ci->faces);
    return nullptr;
  }
  if (!vulkan) n.gl_minor = gles3_minor();
  // Even a one-slot game may face a rotating set of runtime images.
  if (n.gl_minor >= 0 && ci->levels == 1 && ci->faces == 1 &&
      (ci->count > 1 || n.slots.images.size() > 1)) {
    if (!create_gl_slots(n, std::size_t(ci->count))) {
      destroy_chains(n);
      failure("CreateTextureSwapChain4 GLES slots", XR_ERROR_OUT_OF_MEMORY);
      return nullptr;
    }
    ring->textures = n.gl_slots;
    static std::once_flag reported;
    std::call_once(reported, [&] {
      log::info("vrapi", "GLES swapchain: {} independent game slots, {} OpenXR images, ES 3.{}",
                ci->count, n.slots.images.size(), n.gl_minor);
    });
  } else {
    for (auto image : n.slots.images) ring->textures.push_back(vulkan ? 0 : std::uint32_t(image));
  }
  ring->owned.assign(ring->textures.size(), false);
  ring->adopted.assign(ring->textures.size(), false);
  n.changed.assign(ring->textures.size(), false);
  if (n.gl_slots.empty()) {
    if (auto r = acquire(*ring, n, n.slots); XR_FAILED(r)) failure("CreateTextureSwapChain4 acquire", r);
  }
  auto token = reinterpret_cast<TextureSwapChain *>(++state().generation);
  natives[token] = std::move(n);
  state().rings[token] = std::move(ring);
  return token;
}
void vrapi_DestroyTextureSwapChain(TextureSwapChain *token) {
  std::lock_guard lock(state().mutex);
  auto it = state().rings.find(token);
  if (it == state().rings.end()) {
    failure("DestroyTextureSwapChain", invalid);
    return;
  }
  session().finish_host_end();  // takes the session lock itself
  std::lock_guard sl(session().mutex);
  if (auto *n = native(token)) destroy_chains(*n);
  natives.erase(token);
  state().rings.erase(it);
}
std::int32_t vrapi_GetTextureSwapChainLength(TextureSwapChain *token) {
  std::lock_guard lock(state().mutex);
  auto it = state().rings.find(token);
  if (it == state().rings.end()) {
    failure("GetTextureSwapChainLength", invalid);
    return 0;
  }
  return std::int32_t(it->second->textures.size());
}
std::uint32_t vrapi_GetTextureSwapChainHandle(TextureSwapChain *token, std::int32_t index) {
  std::lock_guard lock(state().mutex);
  if (state().init.graphics_api == vulkan_api) {
    failure("GetTextureSwapChainHandle GLES handle", unsupported);
    return 0;
  }
  auto it = state().rings.find(token);
  if (it == state().rings.end() || index < 0 || std::size_t(index) >= it->second->textures.size()) {
    failure("GetTextureSwapChainHandle", invalid);
    return 0;
  }
  return it->second->textures[std::size_t(index)];
}
void vrapi_SetTextureSwapChainHandle(TextureSwapChain *token, std::int32_t index, std::uint32_t handle) {
  std::lock_guard lock(state().mutex);
  auto it = state().rings.find(token);
  auto *n = native(token);
  if (!n || it == state().rings.end() || index < 0 || std::size_t(index) >= it->second->textures.size()) {
    failure("SetTextureSwapChainHandle", invalid);
    return;
  }
  auto &ring = *it->second;
  if (n->vulkan || gl_target(ring) == GL_TEXTURE_CUBE_MAP) {
    failure("SetTextureSwapChainHandle target", unsupported);
    return;
  }
  const auto slot = std::size_t(index);
  // Unity clears the slots it does not draw with texture 0.
  if (!handle || ring.textures[slot] == handle) return;
  const bool restore = handle == (n->gl_slots.empty() ? n->slots.images[slot] : n->gl_slots[slot]);
  if (!restore) {
    for (const auto &[other_token, other] : natives)
      if (!other.vulkan && (std::ranges::find(other.slots.images, handle) != other.slots.images.end() ||
                            std::ranges::find(other.gl_slots, handle) != other.gl_slots.end())) {
        failure("SetTextureSwapChainHandle another runtime slot", invalid);
        return;
      }
  }
  ring.textures[slot] = handle;
  ring.adopted[slot] = !restore;
  n->changed[slot] = !restore;
}
std::int32_t vrapi_GetTextureSwapChainSamplerState(TextureSwapChain *token, TextureSamplerState *out) {
  std::lock_guard lock(state().mutex);
  auto it = state().rings.find(token);
  if (it == state().rings.end() || !out) {
    failure("GetTextureSwapChainSamplerState", invalid);
    return invalid;
  }
  *out = it->second->sampler;
  return success;
}
std::int32_t vrapi_SetTextureSwapChainSamplerState(TextureSwapChain *token, const TextureSamplerState *sampler) {
  std::lock_guard lock(state().mutex);
  auto it = state().rings.find(token);
  if (it == state().rings.end() || !sampler || !valid_sampler(*sampler)) {
    failure("SetTextureSwapChainSamplerState", invalid);
    return invalid;
  }
  // The compositor samples with its own state; the game reads it back.
  it->second->sampler = *sampler;
  return success;
}
std::int32_t vrapi_SubmitFrame2(Mobile *mobile, const Submit *frame) {
  remote_emulation::frame(mobile);
  return submit_frame<NativeImages>(mobile, frame, nullptr);
}
void vrapi_SubmitFrame(Mobile *mobile, const LegacyFrame *legacy) {
  remote_emulation::frame(mobile);
  submit_legacy_frame<NativeImages>(mobile, legacy);
}

std::int32_t vrapi_CreateSystemVulkan(const SystemVulkan *info) {
  std::lock_guard lock(state().mutex);
  if (!state().initialized || state().init.graphics_api != vulkan_api) return not_initialized;
  if (!info || !info->instance || !info->physical || !info->device) return invalid;
  if (!state().rings.empty() || state().mobile) return invalid_operation;
  return vrapi_native::vulkan::bind_system(*info);
}
void vrapi_DestroySystemVulkan() {
  std::lock_guard lock(state().mutex);
  if (!vrapi_native::vulkan::bound()) return;
  if (state().mobile || !state().rings.empty()) {
    failure("DestroySystemVulkan", invalid_operation);
    return;
  }
  vrapi_native::vulkan::unbind_system();
}
VkImage vrapi_GetTextureSwapChainBufferVulkan(TextureSwapChain *token, std::int32_t slot) {
  std::lock_guard lock(state().mutex);
  auto *n = native(token);
  if (!n || !n->vulkan || slot < 0 || std::size_t(slot) >= n->slots.images.size()) {
    failure("GetTextureSwapChainBufferVulkan", invalid);
    return VK_NULL_HANDLE;
  }
  return vk_image(n->slots, slot);
}
std::int32_t vrapi_GetTextureSwapChainBufferFoveationVulkan(TextureSwapChain *token, std::int32_t slot,
                                                         VkImage *image, std::uint32_t *width,
                                                         std::uint32_t *height) {
  std::lock_guard lock(state().mutex);
  // VrApi_Vulkan.h requires a null image and zero dimensions on failure; full-rate
  // composition has no density image, which is a valid empty result (as on PC).
  if (image) *image = VK_NULL_HANDLE;
  if (width) *width = 0;
  if (height) *height = 0;
  auto *n = native(token);
  if (!image || !width || !height || !n || !n->vulkan || slot < 0 || std::size_t(slot) >= n->slots.images.size())
    return invalid;
  return success;
}
}  // namespace guest
}  // namespace venture::hle::vrapi
