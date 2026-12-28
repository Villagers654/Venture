#include "common/environment.h"
#include "core/thread_lifetime.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <optional>
#include <sstream>

#include <vulkan/vulkan.h>

#include "common/log.h"
#include "core/signals.h"
#include "core/thread.h"
#include "core/guest_storage.h"
#include "core/process.h"
#include "hle/gles/flat_integer_varyings.h"
#include "core/pipeline_stats.h"
#include "core/wait.h"
#include "hle/egl/egl.h"
#include "hle/gles/gles_state.h"
#include "gfx/a32_handles.h"
#include "gfx/gpu_device.h"
#include "gfx/texture_decode.h"

namespace venture::gfx {
GLint guest_max_samples() {
  static const GLint value = [] {
    const char* text = environment::getenv("VENTURE_GLES_MAX_SAMPLES");
    const int parsed = text ? std::atoi(text) : 0;
    return parsed > 0 ? GLint(parsed) : GLint(4);
  }();
  return value;
}
namespace {
std::mutex context_lock;
std::map<EGLContext, std::shared_ptr<GlContextState>> states;
// Callback user pointers can still be held by an ANGLE worker at context
// destruction. Keep these small records until process exit; never a dangling
// PC.
std::vector<std::shared_ptr<GlCallback>> retired_callbacks;
std::shared_ptr<GlContextState>& current_state() { return thread_lifetime::local<std::shared_ptr<GlContextState>, struct GlCurrentState>(); }
std::set<GLenum>& no_context_errors() { return thread_lifetime::local<std::set<GLenum>, struct GlNoContextErrors>(); }
// VENTURE_GL_DEBUG: every context logs ANGLE's KHR_debug messages (validation,
// performance, internal errors). Opt-in: debug output costs ANGLE per call.
// Errors Venture reads back are logged without it (note_angle_gl_error).
bool verbose_gl_debug() {
  static const bool enabled = environment::getenv("VENTURE_GL_DEBUG") != nullptr;
  return enabled;
}
void GL_APIENTRY debug_callback(GLenum source, GLenum type, GLuint id, GLenum severity,
                                GLsizei length, const GLchar* message,
                                const void* user) noexcept;
// Whether the shared GPU samples ASTC itself rather than through ANGLE's
// decode.
bool native_astc() {
  auto& gpu = gpu_device();
  auto features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(
      gpu.get_instance_proc_addr
          ? gpu.get_instance_proc_addr(gpu.instance, "vkGetPhysicalDeviceFeatures")
          : nullptr);
  if (!features || !gpu.physical_device) return true;
  VkPhysicalDeviceFeatures supported{};
  features(gpu.physical_device, &supported);
  return supported.textureCompressionASTC_LDR;
}
void build_extensions(GlContextState& state) {
  const auto* raw =
      angle_function<PFNGLGETSTRINGPROC, "glGetString">()(GL_EXTENSIONS);
  if (!raw) return;
  const auto* text = reinterpret_cast<const char*>(raw);
  const auto* version = reinterpret_cast<const char*>(
      angle_function<PFNGLGETSTRINGPROC, "glGetString">()(GL_VERSION));
  if (version && std::strlen(version) > 10 && version[10] >= '2' &&
      version[10] <= '3')
    state.major_version = version[10] - '0';
  const auto* renderer = reinterpret_cast<const char*>(
      angle_function<PFNGLGETSTRINGPROC, "glGetString">()(GL_RENDERER));
  if (version && renderer) state.version_string = host_gl_version(version, renderer, angle_shader_options());
  // ANGLE offers ASTC on every Vulkan GPU and, without native support (NVIDIA,
  // AMD), decodes it to RGBA8 itself. Those textures overran 8 GB GPUs
  // (Hellsweeper VR: 11.6 GB in use, GL_OUT_OF_MEMORY, black screen), so the
  // HLE fallback takes ASTC over and stores BC7 where ANGLE has BPTC.
  // VENTURE_TEXTURE_COMPRESSION=never (Settings > Runtime) keeps ANGLE's
  // RGBA8; auto has no budget feed here, so it compresses like always.
  const char* compression = std::getenv("VENTURE_TEXTURE_COMPRESSION");
  const bool compress =
      state.major_version >= 3 &&
      has_extension(text, "GL_EXT_texture_compression_bptc") &&
      !(compression && (!std::strcmp(compression, "never") ||
                        !std::strcmp(compression, "0")));
  // Where the GPU samples ASTC, ANGLE passes it straight to Vulkan and the
  // fallback stays off; VENTURE_NATIVE_ASTC=0 turns it on regardless.
  state.astc_fallback =
      !has_extension(text, "GL_KHR_texture_compression_astc_ldr") ||
      (compress && !native_astc()) || !native_astc_allowed();
  state.bc7_fallback = state.astc_fallback && compress;
  GLint minor = 0;
  if (state.major_version >= 3)
    angle_function<PFNGLGETINTEGERVPROC, "glGetIntegerv">()(GL_MINOR_VERSION, &minor);
  std::istringstream input(text);
  for (std::string name; input >> name;)
    // ANGLE_multiview_multisample requires ES 3.1, or the ES 3.0-only
    // ANGLE_texture_multisample entry points which we do not expose. The
    // fallback offers ASTC LDR 2D only, not ANGLE's HDR/3D/decode-mode forms.
    if (gl_extension_supported(name) &&
        (name != "GL_ANGLE_multiview_multisample" ||
         (state.major_version >= 3 && minor >= 1)) &&
        !(state.astc_fallback && name.find("_astc") != std::string::npos))
      state.extensions.push_back(std::move(name));
  if (state.astc_fallback)
    state.extensions.emplace_back("GL_KHR_texture_compression_astc_ldr");
  for (const auto& name : state.extensions) {
    if (!state.extension_string.empty()) state.extension_string += ' ';
    state.extension_string += name;
  }
  state.buffer_storage = has_extension(state.extension_string, "GL_EXT_buffer_storage");
  state.extensions_ready = true;
  // What the game sees decides its render path (UE4 picks framebuffer
  // fetch, depth fetch and multiview MSAA from this list), and the list
  // follows the host's Vulkan capabilities. Once per process, near the log's
  // start, which debug reports keep.
  static std::once_flag reported;
  std::call_once(reported, [&] {
    log::info("gles", "Guest GLES {}.{} on {}: {} extensions: {}", state.major_version, minor,
              renderer ? renderer : "?", state.extensions.size(), state.extension_string);
  });
  if (verbose_gl_debug()) {
    if (auto fn = reinterpret_cast<PFNGLDEBUGMESSAGECALLBACKPROC>(
            angle_proc("glDebugMessageCallbackKHR"))) {
      angle_function<PFNGLENABLEPROC, "glEnable">()(GL_DEBUG_OUTPUT_KHR);
      fn(debug_callback, state.callback.get());
    }
  }
}
const GLubyte* get_string(GLenum name) {
  if (name == GL_EXTENSIONS)
    if (auto state = current_gl_state())
      return reinterpret_cast<const GLubyte*>(state->extension_string.c_str());
  const auto* value = angle_function<PFNGLGETSTRINGPROC, "glGetString">()(name);
  if (value && name == GL_VERSION)
    if (auto state = current_gl_state(); state && !state->version_string.empty())
      return reinterpret_cast<const GLubyte*>(state->version_string.c_str());
  // Both native glGetString and Java GLES queries use this path. UE4 chooses
  // its Android device profile using GL_RENDERER, separately from GL_VERSION
  // and extension/feature support. Present the same headset as Build/VrApi.
  // Query ANGLE first to retain its no-current-context/error behavior.
  if (value && name == GL_RENDERER) {
    const auto renderer = process_config().device_identity->gpu_renderer;
    if (!renderer.empty()) return reinterpret_cast<const GLubyte*>(renderer.data());
  }
  return value;
}
}  // namespace
std::string host_gl_version(std::string_view version, std::string_view renderer, std::string_view shader_options) {
  std::uint64_t hash = 0xcbf29ce484222325ull;  // FNV-1a
  for (unsigned char c : renderer) hash = (hash ^ c) * 0x100000001b3ull;
  // ANGLE keys its own blobs on compile options, but glProgramBinary also
  // accepts programs compiled before forceInitShaderVariables was enabled.
  for (unsigned char c : shader_options) hash = (hash ^ c) * 0x100000001b3ull;
  return std::format("{} host {:016x}", version, hash);
}
namespace {
const GLubyte* get_string_i(GLenum name, GLuint index) {
  if (name == GL_EXTENSIONS)
    if (auto state = current_gl_state()) {
      if (index >= state->extensions.size()) {
        gl_error(GL_INVALID_VALUE);
        return nullptr;
      }
      return reinterpret_cast<const GLubyte*>(state->extensions[index].c_str());
    }
  return angle_function<PFNGLGETSTRINGIPROC, "glGetStringi">()(name, index);
}
const GLubyte* get_string32(GLenum name) {
  return reinterpret_cast<const GLubyte*>(guest_string(reinterpret_cast<const char*>(get_string(name))));
}
const GLubyte* get_string_i32(GLenum name, GLuint index) {
  return reinterpret_cast<const GLubyte*>(
      guest_string(reinterpret_cast<const char*>(get_string_i(name, index))));
}
template <class T>
bool query(GLenum name, T* value) {
  if (!value) return false;
  if (auto state = current_gl_state()) {
    if (name == GL_CONTEXT_FLAGS && state->no_error) {
      GLint flags = 0;
      angle_function<PFNGLGETINTEGERVPROC, "glGetIntegerv">()(name, &flags);
      *value = static_cast<T>(flags | GL_CONTEXT_FLAG_NO_ERROR_BIT_KHR);
      return true;
    }
    if (name == GL_NUM_EXTENSIONS) {
      *value = static_cast<T>(state->extensions.size());
      return true;
    }
    if (name == GL_MAX_SAMPLES || name == GL_MAX_COLOR_TEXTURE_SAMPLES ||
        name == GL_MAX_DEPTH_TEXTURE_SAMPLES || name == GL_MAX_INTEGER_SAMPLES ||
        name == GL_MAX_FRAMEBUFFER_SAMPLES) {
      GLint host = 0;
      angle_function<PFNGLGETINTEGERVPROC, "glGetIntegerv">()(name, &host);
      *value = static_cast<T>(std::min(host, guest_max_samples()));
      return true;
    }
    if (state->astc_fallback && (name == GL_NUM_COMPRESSED_TEXTURE_FORMATS ||
                                 name == GL_COMPRESSED_TEXTURE_FORMATS)) {
      auto formats = guest_compressed_formats();
      if (name == GL_NUM_COMPRESSED_TEXTURE_FORMATS)
        *value = static_cast<T>(formats.size());
      else
        std::ranges::transform(formats, value,
                               [](GLint f) { return static_cast<T>(f); });
      return true;
    }
  }
  return false;
}
void get_integer(GLenum name, GLint* value) {
  if (!query(name, value))
    angle_function<PFNGLGETINTEGERVPROC, "glGetIntegerv">()(name, value);
}
void get_integer64(GLenum name, std::int64_t* value) {
  if (!query(name, value))
    angle_function<void (*)(GLenum, std::int64_t*), "glGetInteger64v">()(name,
                                                                       value);
}
void get_float(GLenum name, GLfloat* value) {
  if (!query(name, value))
    angle_function<PFNGLGETFLOATVPROC, "glGetFloatv">()(name, value);
}
void get_boolean(GLenum name, GLboolean* value) {
  GLint i{};
  if (name != GL_COMPRESSED_TEXTURE_FORMATS && query(name, &i) && value) {
    *value = i != 0;
    return;
  }
  if (name == GL_COMPRESSED_TEXTURE_FORMATS && current_gl_state() &&
      current_gl_state()->astc_fallback && value) {
    auto formats = guest_compressed_formats();
    std::ranges::fill(std::span(value, formats.size()), GL_TRUE);
    return;
  }
  angle_function<PFNGLGETBOOLEANVPROC, "glGetBooleanv">()(name, value);
}
GLenum get_error() {
  auto& errors = current_state() ? current_state()->errors : no_context_errors();
  if (current_state() && current_state()->no_error) {
    // KHR_no_error: "All calls to GetError will return NO_ERROR or
    // OUT_OF_MEMORY." ANGLE still validates; drop what it reports.
    preserve_gl_errors();
    const bool out_of_memory = errors.contains(GL_OUT_OF_MEMORY);
    errors.clear();
    return out_of_memory ? GL_OUT_OF_MEMORY : GL_NO_ERROR;
  }
  if (!errors.empty()) {
    auto it = errors.begin();
    auto error = *it;
    errors.erase(it);
    return error;
  }
  const GLenum error = angle_function<PFNGLGETERRORPROC, "glGetError">()();
  note_angle_gl_error(error, "guest glGetError");
  return error;
}
bool valid_buffer_label(GLenum type, GLuint name) {
  // EXT_debug_label, Errors: labeling a name which is not an object of the
  // specified type generates INVALID_OPERATION. A generated, never-bound
  // buffer is only a reserved name. ANGLE's no-error path dereferences null
  // for it, so retain this boundary check even in no-error guest contexts.
  if (type != GL_BUFFER_OBJECT_EXT) return true;
  if (!current_gl_state() || !angle_function<PFNGLISBUFFERPROC, "glIsBuffer">()(name)) {
    gl_error(GL_INVALID_OPERATION);
    static std::atomic<unsigned> reports{0};
    if (reports.fetch_add(1) < 8)
      log::warn("gles", "Debug label rejected for nonexistent object type={:#x} name={}", type, name);
    return false;
  }
  return true;
}
void label_object(GLenum type, GLuint name, GLsizei length, const GLchar* label) {
  if (length < 0) { gl_error(GL_INVALID_VALUE); return; }
  if (valid_buffer_label(type, name))
    angle_function<PFNGLLABELOBJECTEXTPROC, "glLabelObjectEXT">()(type, name, length, label);
}
void get_object_label(GLenum type, GLuint name, GLsizei size, GLsizei* length, GLchar* label) {
  if (size < 0) { gl_error(GL_INVALID_VALUE); return; }
  if (valid_buffer_label(type, name))
    angle_function<PFNGLGETOBJECTLABELEXTPROC, "glGetObjectLabelEXT">()(type, name, size, length, label);
}
void GL_APIENTRY debug_callback(GLenum source, GLenum type, GLuint id,
                                GLenum severity, GLsizei length,
                                const GLchar* message,
                                const void* user) noexcept {
  if (verbose_gl_debug() && message) {
    const auto count = length > 0 ? static_cast<std::size_t>(length) : std::strlen(message);
    log::info("angle", "GL debug source 0x{:x} type 0x{:x} id {} severity 0x{:x}: {}", source,
              type, id, severity, std::string_view(message, count));
  }
  auto* state = static_cast<GlCallback*>(const_cast<void*>(user));
  GuestAddr callback{}, data{};
  {
    std::lock_guard lock(state->lock);
    callback = state->function;
    data = state->user;
  }
  if (!callback) return;
  try {
    auto* thread = GuestThread::current();
    if (!thread) thread = &GuestThread::adopt_current();
    if (thread->cpu().isa() == GuestIsa::a32) {
      GuestStorage text;
      auto count = length > 0 ? static_cast<std::size_t>(length) : std::strlen(message);
      auto address = text.string(std::string_view(message, count));
      hle::a32::CallBuilder32 args;
      args.value(source).value(type).value(id).value(severity).value(length).pointer(h2g(address)).pointer(data);
      thread->call32(callback, args);
    } else thread->call(callback,
                 {source, type, id, severity,
                  static_cast<std::uint64_t>(length), h2g(message), data});
  } catch (const std::exception& e) {
    log::error("gles", "Guest GL debug callback failed: {}", e.what());
  } catch (...) {
    log::error("gles", "Guest GL debug callback failed");
  }
}
void set_debug_callback(GuestAddr callback, GuestAddr user) {
  auto state = current_gl_state();
  if (!state) {
    gl_error(GL_INVALID_OPERATION);
    return;
  }
  {
    std::lock_guard lock(state->callback->lock);
    state->callback->function = callback;
    state->callback->user = user;
    state->callback->guest_calls.store(callback != 0, std::memory_order_release);
  }
  auto fn = reinterpret_cast<PFNGLDEBUGMESSAGECALLBACKPROC>(
      angle_proc("glDebugMessageCallbackKHR"));
  if (!fn)
    fn =
        angle_function<PFNGLDEBUGMESSAGECALLBACKPROC, "glDebugMessageCallback">();
  const bool install = callback || verbose_gl_debug();
  fn(install ? debug_callback : nullptr, install ? state->callback.get() : nullptr);
}
void get_pointer(GLenum name, void** value) {
  if (auto state = current_gl_state(); state && value &&
                                       (name == GL_DEBUG_CALLBACK_FUNCTION ||
                                        name == GL_DEBUG_CALLBACK_USER_PARAM)) {
    std::lock_guard lock(state->callback->lock);
    *value = g2h(name == GL_DEBUG_CALLBACK_FUNCTION ? state->callback->function
                                                    : state->callback->user);
    return;
  }
  auto fn =
      reinterpret_cast<PFNGLGETPOINTERVPROC>(angle_proc("glGetPointervKHR"));
  if (!fn) fn = angle_function<PFNGLGETPOINTERVPROC, "glGetPointerv">();
  fn(name, value);
}
GLenum client_wait(GLsync sync, GLbitfield flags, std::uint64_t timeout) {
  const auto start = std::chrono::steady_clock::now();
  auto remaining = timeout;
  for (;;) {
    auto result = angle_function<PFNGLCLIENTWAITSYNCPROC, "glClientWaitSync">()(
        sync, flags, std::min<std::uint64_t>(remaining, 1000000));
    if (result != GL_TIMEOUT_EXPIRED || remaining == 0) return result;
    flags = 0;
    if (auto* thread = GuestThread::current())
      signals::deliver_pending(*thread);
    const auto elapsed = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start)
            .count());
    if (elapsed >= timeout) return GL_TIMEOUT_EXPIRED;
    remaining = timeout - elapsed;
  }
}
void finish() {
  auto state = current_gl_state();
  if (!state || state->major_version < 3) {
    angle_function<PFNGLFINISHPROC, "glFinish">()();
    return;
  }
  auto fence = angle_function<PFNGLFENCESYNCPROC, "glFenceSync">()(
      GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  if (!fence) return;
  client_wait(fence, GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_IGNORED);
  angle_function<PFNGLDELETESYNCPROC, "glDeleteSync">()(fence);
}
// VENTURE_GL_PROGRAM_TIMING=1 (off by default): wall time guest threads spend in
// ANGLE's shader compile/link entry points. ANGLE links asynchronously and
// resolves at status queries, so those are timed too. Logged once a second.
// VENTURE_COMPILE_TRACE also records each call (core/pipeline_stats.h).
const bool program_timing = venture::environment::getenv("VENTURE_GL_PROGRAM_TIMING") != nullptr ||
                            venture::profile::compile_trace_enabled();
constexpr const char* timed_names[]{"compile", "link", "binary", "getprogramiv", "getshaderiv", "getbinary"};
std::atomic<std::uint64_t> timed_calls[6], timed_ns[6], timed_max_ns[6];
std::atomic<std::int64_t> timing_logged{0};
struct ProgramTimer {
  int slot;
  std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
  ~ProgramTimer() {
    const auto now = std::chrono::steady_clock::now();
    const auto ns = static_cast<std::uint64_t>((now - begin).count());
    // Status queries are timed only when they wait for a link or compile.
    if (slot < 3 || ns >= 100'000)
      venture::profile::trace_compile(std::format("gl_{}", timed_names[slot]),
                                      venture::monotonic_ns() - static_cast<std::int64_t>(ns), ns);
    timed_calls[slot] += 1;
    timed_ns[slot] += ns;
    for (auto max = timed_max_ns[slot].load(); ns > max && !timed_max_ns[slot].compare_exchange_weak(max, ns);) {}
    const auto second = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    if (auto last = timing_logged.load(); second > last && timing_logged.compare_exchange_strong(last, second)) {
      std::string line;
      for (int i = 0; i < 6; ++i)
        line += std::format(" {}={}/{:.1f}ms/max{:.1f}ms", timed_names[i], timed_calls[i].load(),
                            timed_ns[i].load() / 1e6, timed_max_ns[i].load() / 1e6);
      log::info("gles", "program timing:{}", line);
    }
  }
};
std::atomic<bool> raised_shader_versions{false};
// The joined source with integer varyings made flat, or nothing when the
// source is unchanged (or unreadable, which ANGLE then reports itself).
std::optional<std::string> flat_varying_source(GLenum type, GLsizei count,
                                               const GLchar* const* strings, const GLint* lengths) {
  if (count <= 0 || !strings || (type != GL_VERTEX_SHADER && type != GL_FRAGMENT_SHADER))
    return std::nullopt;
  std::string original;
  for (GLsizei i = 0; i < count; ++i) {
    if (!strings[i]) return std::nullopt;
    if (lengths && lengths[i] >= 0) original.append(strings[i], std::size_t(lengths[i]));
    else original.append(strings[i]);
  }
  auto versioned = version_first_line(original);
  // GL_MAJOR_VERSION is an ES 3.0 query; only an ES 3 shader asks, so an
  // ES 2 context never sees the INVALID_ENUM it would raise there.
  GLint major = 0, minor = 0;
  if (versioned.starts_with("#version 300 es")) {
    angle_function<PFNGLGETINTEGERVPROC, "glGetIntegerv">()(GL_MAJOR_VERSION, &major);
    angle_function<PFNGLGETINTEGERVPROC, "glGetIntegerv">()(GL_MINOR_VERSION, &minor);
  }
  const bool supports_310 = major > 3 || (major == 3 && minor >= 1);
  auto corrected = flat_integer_varyings(adreno_glsl_leniencies(versioned, supports_310), type == GL_VERTEX_SHADER);
  if (type == GL_FRAGMENT_SHADER) corrected = default_float_precision(corrected);
  if (corrected == original) return std::nullopt;
  if (corrected.starts_with("#version 310 es") && versioned.starts_with("#version 300 es"))
    raised_shader_versions.store(true, std::memory_order_relaxed);
  log::debug("gles", "repaired shader source (Adreno leniencies, integer varyings) type={:#x}", type);
  return corrected;
}
// ESSL 3.00 section 10.2: a program's shaders share one version. Once a shader
// was raised to 3.10 for its uniform locations (adreno_glsl_leniencies), its
// program's "#version 300 es" shaders are raised and recompiled before the
// link, as Adreno links them. Games whose shaders were never raised skip this.
void match_raised_versions(GLuint program) {
  GLuint shaders[8]{};
  GLsizei count = 0;
  angle_function<PFNGLGETATTACHEDSHADERSPROC, "glGetAttachedShaders">()(program, 8, &count, shaders);
  if (count < 2) return;
  std::vector<std::string> sources(static_cast<std::size_t>(count));
  bool raised = false, older = false;
  for (GLsizei i = 0; i < count; ++i) {
    GLint length = 0;
    angle_function<PFNGLGETSHADERIVPROC, "glGetShaderiv">()(shaders[i], GL_SHADER_SOURCE_LENGTH, &length);
    if (length <= 1) continue;
    auto& text = sources[std::size_t(i)];
    text.resize(std::size_t(length));
    GLsizei written = 0;
    angle_function<PFNGLGETSHADERSOURCEPROC, "glGetShaderSource">()(shaders[i], length, &written, text.data());
    text.resize(std::size_t(std::max<GLsizei>(written, 0)));
    raised |= text.starts_with("#version 310 es");
    older |= text.starts_with("#version 300 es");
  }
  if (!raised || !older) return;
  for (GLsizei i = 0; i < count; ++i) {
    auto& text = sources[std::size_t(i)];
    if (!text.starts_with("#version 300 es")) continue;
    text.replace(0, 15, "#version 310 es");
    const GLchar* data = text.data();
    const GLint size = static_cast<GLint>(text.size());
    angle_function<PFNGLSHADERSOURCEPROC, "glShaderSource">()(shaders[i], 1, &data, &size);
    angle_function<PFNGLCOMPILESHADERPROC, "glCompileShader">()(shaders[i]);
    log::debug("gles", "raised shader {} to ESSL 3.10 to match its program {}", shaders[i], program);
  }
}
void compile_shader(GLuint shader) {
  static const auto fn = angle_function<PFNGLCOMPILESHADERPROC, "glCompileShader">();
  ProgramTimer timer{0};
  fn(shader);
}
void link_program(GLuint program) {
  static const auto fn = angle_function<PFNGLLINKPROGRAMPROC, "glLinkProgram">();
  std::optional<ProgramTimer> timer;
  if (program_timing) timer.emplace(1);
  if (raised_shader_versions.load(std::memory_order_relaxed)) match_raised_versions(program);
  fn(program);
}
void program_binary(GLuint program, GLenum format, const void* binary, GLsizei length) {
  static const auto fn = angle_function<PFNGLPROGRAMBINARYPROC, "glProgramBinary">();
  ProgramTimer timer{2};
  fn(program, format, binary, length);
}
// A failed compile or link that the game reads back is logged with the
// driver's info log, so a game that quits on one (Unreal's fatal shader-state
// error) leaves its reason in the debug report. Logging happens only on the
// game's own status query, so a parallel compile is never forced to finish.
template <class GetLog>
void log_build_failure(const char* what, GLuint object, GetLog get_log) {
  static std::atomic<unsigned> reports{0};
  if (reports.fetch_add(1, std::memory_order_relaxed) >= 16) return;
  std::string text(4096, '\0');
  GLsizei length = 0;
  get_log(object, static_cast<GLsizei>(text.size()), &length, text.data());
  text.resize(static_cast<std::size_t>(std::clamp<GLsizei>(length, 0, static_cast<GLsizei>(text.size()))));
  while (!text.empty() && (text.back() == '\n' || text.back() == '\0')) text.pop_back();
  log::warn("gles", "{} {} failed: {}", what, object, text.empty() ? "(no info log)" : text);
}
void get_programiv(GLuint program, GLenum name, GLint* value) {
  static const auto fn = angle_function<PFNGLGETPROGRAMIVPROC, "glGetProgramiv">();
  {
    std::optional<ProgramTimer> timer;
    if (program_timing) timer.emplace(3);
    fn(program, name, value);
  }
  if (name == GL_LINK_STATUS && value && *value == GL_FALSE)
    log_build_failure("Program link", program, angle_function<PFNGLGETPROGRAMINFOLOGPROC, "glGetProgramInfoLog">());
}
void get_shaderiv(GLuint shader, GLenum name, GLint* value) {
  static const auto fn = angle_function<PFNGLGETSHADERIVPROC, "glGetShaderiv">();
  {
    std::optional<ProgramTimer> timer;
    if (program_timing) timer.emplace(4);
    fn(shader, name, value);
  }
  if (name == GL_COMPILE_STATUS && value && *value == GL_FALSE)
    log_build_failure("Shader compile", shader, angle_function<PFNGLGETSHADERINFOLOGPROC, "glGetShaderInfoLog">());
}
void get_program_binary(GLuint program, GLsizei size, GLsizei* length, GLenum* format, void* binary) {
  static const auto fn = angle_function<PFNGLGETPROGRAMBINARYPROC, "glGetProgramBinary">();
  ProgramTimer timer{5};
  fn(program, size, length, format, binary);
}
}  // namespace
const GLubyte* gles_host_string(GLenum name) {
  return get_string(name);
}
const GLubyte* gles_host_string_i(GLenum name, GLuint index) {
  return get_string_i(name, index);
}
GLint gles_host_extension_count() {
  GLint count = 0;
  get_integer(GL_NUM_EXTENSIONS, &count);
  return count;
}
GLenum gles_host_error() { return get_error(); }
void gles_context_created(EGLContext context, EGLContext share, bool no_error) {
  std::lock_guard lock(context_lock);
  auto state = std::make_shared<GlContextState>();
  state->no_error = no_error;
  if (auto it = states.find(share); it != states.end())
    state->textures = it->second->textures;
  auto it = states.find(share);
  state->buffers32 = it == states.end() ? std::make_shared<BufferGroup32>() : it->second->buffers32;
  states[context] = std::move(state);
}
void gles_context_destroyed(EGLContext context) {
  std::lock_guard lock(context_lock);
  auto it = states.find(context);
  if (it != states.end()) {
    retired_callbacks.push_back(it->second->callback);
    states.erase(it);
  }
}
void gles_context_bound(EGLContext context) {
  std::lock_guard lock(context_lock);
  auto it = states.find(context);
  current_state() = it == states.end() ? nullptr : it->second;
  if (current_state()) current_state()->draw_astc.reset();
}
std::shared_ptr<GlContextState> current_gl_state() {
  if (current_state() && !current_state()->extensions_ready) build_extensions(*current_state());
  return current_state();
}
GlContextState* current_gl_dispatch_state() noexcept { return current_state().get(); }
void begin_gl_render_timing() {
  static const bool enabled = [] {
    const auto* path = venture::environment::getenv("VENTURE_VULKAN_GPU_TIMING");
    return path && *path;
  }();
  if (!enabled || !current_state() || current_state()->active_render_timer >= 0) return;
  auto state = current_gl_state();
  const auto* extensions = angle_function<PFNGLGETSTRINGPROC, "glGetString">()(GL_EXTENSIONS);
  if (!extensions || !has_extension(reinterpret_cast<const char*>(extensions),
                                    "GL_EXT_disjoint_timer_query")) return;
  for (std::size_t i = 0; i < state->render_timers.size(); ++i) {
    auto& timer = state->render_timers[i];
    if (timer.pending) continue;
    if (!timer.queries[0])
      angle_function<PFNGLGENQUERIESEXTPROC, "glGenQueriesEXT">()(2, timer.queries);
    timer.invalid = false;
    angle_function<PFNGLQUERYCOUNTEREXTPROC, "glQueryCounterEXT">()(
        timer.queries[0], GL_TIMESTAMP_EXT);
    state->active_render_timer = int(i);
    return;
  }
  // A saturated ring is missing coverage, never a reason to stall the game.
}
std::vector<GlRenderTiming> end_gl_render_timing(std::uint64_t frame) {
  std::vector<GlRenderTiming> samples;
  if (!current_state()) return samples;
  auto& state = *current_state();
  const bool allocated = std::any_of(state.render_timers.begin(), state.render_timers.end(),
                                    [](const auto& timer) { return timer.queries[0] != 0; });
  if (!allocated) return samples;
  GLint disjoint = 0;
  angle_function<PFNGLGETINTEGERVPROC, "glGetIntegerv">()(GL_GPU_DISJOINT_EXT, &disjoint);
  if (disjoint)
    for (auto& timer : state.render_timers) timer.invalid = true;
  auto get = angle_function<PFNGLGETQUERYOBJECTUI64VEXTPROC, "glGetQueryObjectui64vEXT">();
  for (auto& timer : state.render_timers) {
    if (!timer.pending) continue;
    GLuint64 begin_ready = 0, end_ready = 0;
    get(timer.queries[0], GL_QUERY_RESULT_AVAILABLE_EXT, &begin_ready);
    get(timer.queries[1], GL_QUERY_RESULT_AVAILABLE_EXT, &end_ready);
    if (!begin_ready || !end_ready) continue;
    GLuint64 begin = 0, end = 0;
    get(timer.queries[0], GL_QUERY_RESULT_EXT, &begin);
    get(timer.queries[1], GL_QUERY_RESULT_EXT, &end);
    samples.push_back({timer.frame, begin, end, !timer.invalid && end >= begin});
    timer.pending = false;
  }
  if (state.active_render_timer >= 0) {
    auto& timer = state.render_timers[std::size_t(state.active_render_timer)];
    angle_function<PFNGLQUERYCOUNTEREXTPROC, "glQueryCounterEXT">()(
        timer.queries[1], GL_TIMESTAMP_EXT);
    timer.frame = frame;
    timer.pending = true;
    state.active_render_timer = -1;
  }
  return samples;
}
bool gl_dispatch_needs_run_loop() {
  return gl_dispatch_needs_run_loop(current_state().get());
}
void gl_error(GLenum error) {
  (current_state() ? current_state()->errors : no_context_errors()).insert(error);
  log::debug("gles", "GL error 0x{:x}", error);
  note_angle_gl_error(error, "GL call");
}
void preserve_gl_errors() {
  auto get = angle_function<PFNGLGETERRORPROC, "glGetError">();
  for (GLenum error; (error = get()) != GL_NO_ERROR;) gl_error(error);
}
bool capture_gl_errors() {
  bool ok = true;
  auto get = angle_function<PFNGLGETERRORPROC, "glGetError">();
  for (GLenum error; (error = get()) != GL_NO_ERROR;) {
    gl_error(error);
    ok = false;
  }
  return ok;
}
void guest_shader_source(GLuint shader, GLsizei count, const GLchar* const* strings,
                         const GLint* lengths) {
  static const auto forward = angle_function<PFNGLSHADERSOURCEPROC, "glShaderSource">();
  GLint type = 0;
  if (count > 0 && strings && angle_function<PFNGLISSHADERPROC, "glIsShader">()(shader))
    angle_function<PFNGLGETSHADERIVPROC, "glGetShaderiv">()(shader, GL_SHADER_TYPE, &type);
  if (const auto corrected = flat_varying_source(GLenum(type), count, strings, lengths)) {
    const GLchar* data = corrected->data();
    const GLint size = static_cast<GLint>(corrected->size());
    forward(shader, 1, &data, &size);
    return;
  }
  forward(shader, count, strings, lengths);
}
GLuint guest_shader_program(GLenum type, GLsizei count, const GLchar* const* strings) {
  static const auto forward =
      angle_function<PFNGLCREATESHADERPROGRAMVPROC, "glCreateShaderProgramv">();
  if (const auto corrected = flat_varying_source(type, count, strings, nullptr)) {
    const GLchar* data = corrected->c_str();
    return forward(type, 1, &data);
  }
  return forward(type, count, strings);
}
hle::Handler special_gl_handler(std::string_view name) {
  if (name == "glShaderSource") return wrap<&guest_shader_source>();
  if (name == "glCreateShaderProgramv" || name == "glCreateShaderProgramvEXT")
    return wrap<&guest_shader_program>();
  if (name == "glLabelObjectEXT") return wrap<&label_object>();
  if (name == "glGetObjectLabelEXT") return wrap<&get_object_label>();
  if (name == "glGetString")
    return process_config().isa() == GuestIsa::a32 ? wrap<&get_string32>() : wrap<&get_string>();
  if (name == "glGetStringi")
    return process_config().isa() == GuestIsa::a32 ? wrap<&get_string_i32>() : wrap<&get_string_i>();
  if (name == "glGetIntegerv") return wrap<&get_integer>();
  if (name == "glGetInteger64v") return wrap<&get_integer64>();
  if (name == "glGetFloatv") return wrap<&get_float>();
  if (name == "glGetBooleanv") return wrap<&get_boolean>();
  if (name == "glGetError") return wrap<&get_error>();
  if (auto handler = buffer_gl_handler(name)) return handler;
  if (name == "glDebugMessageCallback" || name == "glDebugMessageCallbackKHR")
    return wrap<&set_debug_callback>();
  if (name == "glGetPointerv" || name == "glGetPointervKHR")
    return wrap<&get_pointer>();
  if (name == "glClientWaitSync") return wrap<&client_wait>();
  if (name == "glFinish") return wrap<&finish>();
  if (name == "glGetProgramiv") return wrap<&get_programiv>();
  if (name == "glGetShaderiv") return wrap<&get_shaderiv>();
  // Linking also matches the ESSL versions of shaders raised for Adreno's
  // leniencies (flat_varying_source), so it is always wrapped.
  if (name == "glLinkProgram") return wrap<&link_program>();
  if (program_timing) {
    if (name == "glCompileShader") return wrap<&compile_shader>();
    if (name == "glProgramBinary" || name == "glProgramBinaryOES") return wrap<&program_binary>();
    if (name == "glGetProgramBinary" || name == "glGetProgramBinaryOES") return wrap<&get_program_binary>();
  }
  return texture_gl_handler(name);
}
namespace {
void get_pointer32(GLenum name, std::uint32_t* value) {
  if (!value) return;
  void* host = nullptr;
  get_pointer(name, &host);
  if (h2g(host) > UINT32_MAX) throw hle::a32::AbiError{err::kEOVERFLOW};
  auto word = h2g32(host);
  hle::a32::write_bytes(h2g(value), &word, 4);
}
}
void register_gles32_semantics() {
  for (auto library : {"libGLESv2.so", "libGLESv3.so"}) {
    hle::a32::register_adapter(library, "glDebugMessageCallback", a32::wrap<&set_debug_callback>());
    hle::a32::register_adapter(library, "glDebugMessageCallbackKHR", a32::wrap<&set_debug_callback>());
    hle::a32::register_adapter(library, "glGetPointerv", a32::wrap<&get_pointer32>());
    hle::a32::register_adapter(library, "glGetPointervKHR", a32::wrap<&get_pointer32>());
    hle::a32::register_adapter(library, "glClientWaitSync", a32::wrap<&client_wait>());
  }
}
}  // namespace venture::gfx
