#pragma once
#include <algorithm>
#include <atomic>
#include <array>
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "gfx/angle.h"
#include "gfx/dispatch.h"
#include "core/guest_storage.h"
namespace venture::gfx {
struct TextureLevel {
  GLenum format{};
  GLint width{}, height{}, depth{};
};
struct TextureJob;
// An ASTC upload whose decode runs in the background. Its GL upload waits until
// a draw may sample the texture, the texture is otherwise used, or the decoded
// data is ready and the render thread has time (textures.cpp).
struct PendingUpload {
  GLuint texture{};
  GLenum target{}, upload_format{};
  GLint level{}, x{}, y{}, z{};
  GLsizei width{}, height{}, depth{};
  bool three = false, blocks = false;
  std::shared_ptr<TextureJob> job;
};
struct ExternalTexture;
struct TextureGroup {
  std::recursive_mutex lock;
  // A SurfaceTexture can be released before its GL name. A deleted GL
  // name can in turn survive as a binding in another shared context.
  std::unordered_map<GLuint, std::shared_ptr<ExternalTexture>> external;
  std::map<std::tuple<GLuint, GLenum, GLint>, TextureLevel> levels;
  std::uint64_t generation = 0;
  // In call order; uploads of one texture are applied in this order.
  std::deque<PendingUpload> pending;
  std::unordered_map<GLuint, unsigned> pending_textures;
  std::size_t pending_bytes = 0;
  std::atomic<std::size_t> pending_count{0};
  // Accessed only while holding lock. An upload can complete before insertion.
  std::optional<std::uint64_t> scanned_completions;
  std::uint64_t queue_edits = 0;

  using PendingIterator = std::deque<PendingUpload>::iterator;
  void enqueue(PendingUpload upload);
  PendingIterator take(PendingIterator it, PendingUpload& upload);

  // Only the opportunistic sweep may skip work. Bound textures and explicit
  // uses always settle first. Snapshot completion *before* inspecting jobs so
  // an out-of-order completion during this walk will wake the next draw.
  template<class Ready, class Submit>
  void drain_ready(std::uint64_t completed, Ready ready, Submit submit) {
    if (scanned_completions == completed) return;
    const bool repeats = pending_textures.size() != pending.size();
    std::vector<GLuint> blocked;
    for (auto it = pending.begin(); it != pending.end();) {
      // Test readiness first. A long tail of unfinished jobs needs no searches.
      if (!ready(*it)) {
        if (repeats) blocked.push_back(it->texture);
        ++it;
        continue;
      }
      if (repeats && std::ranges::find(blocked, it->texture) != blocked.end()) {
        ++it;
        continue;
      }
      // submit takes one item and advances it, timing the removal too.
      const auto version = queue_edits + 1;
      // Budget exhaustion or a reentrant GL operation requires another pass.
      if (!submit(it) || queue_edits != version) return;
    }
    scanned_completions = completed;
  }
};
struct GlCallback {
  std::mutex lock;
  GuestAddr function = 0, user = 0;
  // Dispatch admission only; the callback payload retains its existing lock.
  std::atomic<bool> guest_calls{false};
};
struct BufferMapping32 {
  void* host = nullptr;
  std::int64_t offset = 0, length = 0, size = 0;
  GLenum usage = GL_STATIC_DRAW;
  bool emulated = false;
  GLbitfield access = 0;
  std::unique_ptr<GuestStorage> shadow;
  std::uint64_t capacity = 0;
};
struct BufferDataState {
  std::int64_t size = -1;
  GLenum usage = GL_STATIC_DRAW;
  // OES write maps must preserve unwritten bytes. Only CPU-known contents
  // can seed a shadow; any binding through which the GPU can write opts out.
  bool gpu_writable = false, contents_known = false;
  // Set by the first write map that keeps the bytes it does not overwrite
  // (no INVALIDATE bit, including every OES map). Only such maps read the
  // mirror, so a buffer that always discards its old contents (per-frame
  // streaming) does not copy each upload a second time to keep one.
  bool preserving_maps = false;
  std::vector<std::byte> contents;
};
struct BufferTextureState {
  GLuint buffer = 0;
  // Sticky until texture deletion, including bindings in another shared context.
  bool writable_image = false;
};
struct BufferGroup32 {
  std::recursive_mutex lock;
  using Mappings = std::map<GLuint, std::shared_ptr<BufferMapping32>>;
  Mappings mappings;
  std::map<GLuint, BufferDataState> data;
  std::map<GLuint, BufferTextureState> buffer_textures;
  // A deleted name can denote distinct stores retained by shared contexts.
  // Name-indexed CPU mirrors cannot distinguish those stores safely.
  std::set<GLuint> retired_buffer_names;
  // Retained textures can still have writable image bindings after deletion.
  std::set<GLuint> retired_buffer_texture_names;
  std::atomic<unsigned> emulated_maps{0};
  static constexpr std::uint64_t mirror_limit = 256ull << 20;
  std::uint64_t mirrored_bytes = 0;
  // Shadows of unmapped buffers by capacity, reused by later mappings: each
  // new low mapping costs an address-space allocation and release. Keep
  // the detached map node with its shadow so reuse needs no new record.
  using Spares = std::multimap<std::uint64_t, Mappings::node_type>;
  Spares spare_shadows;
  // Empty pool entry retained when recycling a shadow. Reinsert it on
  // unmap without allocating or risking a guest address-space release.
  Spares::node_type spare_entry;
  std::uint64_t spare_bytes = 0;
  std::set<GLsync> syncs;
  ~BufferGroup32();
};
struct GlContextState {
  struct RenderTimer {
    GLuint queries[2]{};
    std::uint64_t frame = 0;
    bool pending = false, invalid = false;
  };
  std::array<RenderTimer, 32> render_timers{};
  // Textures bound per unit to the targets ASTC fallback textures can have
  // (2D, cube map, 2D array, cube map array), for pending uploads.
  std::vector<std::array<GLuint, 4>> texture_units;
  // A context has its own bindings even when it shares its pending uploads.
  // Cache only an empty intersection. Check the queue version under its lock.
  std::optional<std::uint64_t> checked_texture_queue;
  // After a clean scan a single new name is the only possible match.
  // Binding runs outside the group lock, so defer the lookup to the draw.
  GLuint unchecked_texture = 0;
  void bind_texture_unit(std::size_t slot, GLuint texture) {
    if (texture_units.size() <= active_texture_unit) texture_units.resize(active_texture_unit + 1);
    auto& bound = texture_units[active_texture_unit][slot];
    if (bound != texture) {
      if (unchecked_texture) checked_texture_queue.reset();
      unchecked_texture = texture;
      bound = texture;
    }
  }
  bool bindings_idle() {
    if (checked_texture_queue != textures->queue_edits) return false;
    if (unchecked_texture && textures->pending_textures.contains(unchecked_texture)) return false;
    unchecked_texture = 0;
    return true;
  }
  std::vector<GLuint> pending_bindings() {
    std::vector<GLuint> bound;
    if (bindings_idle()) return bound;
    checked_texture_queue.reset();
    unchecked_texture = 0;
    for (const auto& unit : texture_units)
      for (const auto texture : unit)
        if (texture && textures->pending_textures.contains(texture)) bound.push_back(texture);
    if (bound.empty()) checked_texture_queue = textures->queue_edits;
    return bound;
  }
  bool uploads_idle(bool samples, std::uint64_t completed) {
    return (!samples || bindings_idle()) &&
           textures->scanned_completions == completed;
  }
  std::unordered_map<GLint, std::shared_ptr<ExternalTexture>> external_units;
  GLuint active_texture_unit = 0;
  GLint texture_unit_count = -1;
  int active_render_timer = -1;
  std::shared_ptr<TextureGroup> textures = std::make_shared<TextureGroup>();
  std::vector<std::string> extensions;
  std::string extension_string;
  std::string version_string;  // GL_VERSION with the host token
  bool extensions_ready = false, astc_fallback = false;
  bool buffer_storage = false;
  // ASTC fallback levels stored as BC7 (EXT_texture_compression_bptc) rather
  // than RGBA8: a quarter of the GPU memory.
  bool bc7_fallback = false;
  int major_version = 2;
  // ES 3 reports the same limit for the lifetime of the context.
  GLint max_color_attachments = 0;
  std::map<GLuint, bool> framebuffer_cache;
  std::uint64_t framebuffer_generation = 0;
  std::set<GLenum> errors;
  std::shared_ptr<GlCallback> callback = std::make_shared<GlCallback>();
  std::shared_ptr<BufferGroup32> buffers32;
  // EGL_KHR_create_context_no_error. ANGLE keeps validating; the guest sees
  // the KHR_no_error contract (glGetError in gles.cpp, maps in buffers.cpp).
  bool no_error = false;
  // Observed result for the current draw binding, including framebuffer
  // zero. A bind drops this shortcut. Attachment or storage changes also
  // invalidate the per-object answers.
  std::optional<bool> draw_astc;
  void invalidate_framebuffers() {
    draw_astc.reset();
    framebuffer_cache.clear();
  }
  // Storage returned by maps that failed host validation in a no-error
  // context, by target, until the guest unmaps that target.
  std::map<GLenum, std::unique_ptr<GuestStorage>> discarded_maps;
};
std::shared_ptr<GlContextState> current_gl_state();
// Borrowed owner-thread state, retained by the bound context. Does not initialize
// extensions; dispatch admission must first check gl_dispatch_needs_run_loop().
GlContextState* current_gl_dispatch_state() noexcept;
struct GlRenderTiming {
  std::uint64_t frame, begin_ns, end_ns;
  bool valid;
};
// Diagnostic only: first guest draw/clear/blit through the XR handoff boundary.
// Includes guest offscreen passes and GPU queue starvation between commands;
// excludes Venture's handoff copies. Collection never waits for a result.
void begin_gl_render_timing();
std::vector<GlRenderTiming> end_gl_render_timing(std::uint64_t frame);
// Dispatch-only check; does not initialize extensions or acquire shared ownership.
inline bool gl_dispatch_needs_run_loop(const GlContextState* state) {
  return state && (!state->extensions_ready || state->callback->guest_calls.load(std::memory_order_acquire));
}
bool gl_dispatch_needs_run_loop();
// Declines without waiting if validation could enter a guest-storage owner.
hle::TryHandler gl_draw_dispatch(std::string_view name);
bool try_gl_framebuffer_status(hle::CallContext& ctx);
// UE4 keys program binaries on GL_VERSION and the emulated GL_RENDERER.
// Include ANGLE's real renderer and compiler options in the version token.
std::string host_gl_version(std::string_view version, std::string_view renderer, std::string_view shader_options);
void gl_error(GLenum error);
// glShaderSource and glCreateShaderProgramv with integer varyings made flat.
void guest_shader_source(GLuint shader, GLsizei count, const GLchar* const* strings,
                         const GLint* lengths);
GLuint guest_shader_program(GLenum type, GLsizei count, const GLchar* const* strings);
void preserve_gl_errors();
bool capture_gl_errors();
hle::Handler texture_gl_handler(std::string_view name);
// Applies the texture's pending ASTC uploads (textures.cpp) in the current context.
void settle_texture_uploads(GLuint texture);
std::vector<GLint> guest_compressed_formats();
// Quest 3's Adreno 740 reports 4 for GL_MAX_SAMPLES and the other sample
// limits. Engines pick their MSAA as min(setting, limit); desktop ANGLE's 8 (or
// more) doubled eye-buffer memory past what the driver allocates at PCVR sizes
// (Bait!: 8x multiview depth at 4016x4016, out of memory, device lost).
// Diagnostic: VENTURE_GLES_MAX_SAMPLES raises the limit (device-lost tests).
GLint guest_max_samples();
std::shared_ptr<BufferGroup32> buffer_group();
void* map_buffer(GLenum target, std::int64_t offset, std::int64_t length, GLbitfield access);
void* map_buffer_oes(GLenum target, GLenum access);
void flush_buffer(GLenum target, std::int64_t offset, std::int64_t length);
GLboolean unmap_buffer(GLenum target);
void buffer_pointer32(GLenum target, GLenum pname, std::uint32_t* out);
void delete_buffers(GLsizei count, const GLuint* names);
void delete_buffer_textures(GLsizei count, const GLuint* names);
bool materialize_buffer_maps();
constexpr bool gl_buffer_target_writable(GLenum target) {
  return target == GL_PIXEL_PACK_BUFFER || target == GL_TRANSFORM_FEEDBACK_BUFFER ||
         target == GL_SHADER_STORAGE_BUFFER || target == GL_ATOMIC_COUNTER_BUFFER;
}
hle::TryHandler gl_buffer_dispatch(std::string_view name);
hle::Handler buffer_gl_handler(std::string_view name);
void register_buffer32_adapters();
void register_gles32_adapters();
void register_gles32_semantics();
}  // namespace venture::gfx
