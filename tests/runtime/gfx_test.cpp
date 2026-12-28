#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <iterator>
#include <bit>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <random>
#include <semaphore>
#include <set>
#include <thread>
#include <utility>
#include <vector>
#include <zlib.h>

#include "android/native_window.h"
#include "core/thread.h"
#include "core/thread_runtime.h"
#include "core/hle_runtime.h"
#include "core/process.h"
#include "core/pipeline_stats.h"
#include "gfx/angle.h"
#include "gfx/anisotropy.h"
#include "gfx/foveation.h"
#include "gfx/blob_cache.h"
#include "gfx/dispatch.h"
#include "gfx/gpu_device.h"
#include "hle/gles/gles_state.h"
#include "hle/gles/flat_integer_varyings.h"
#include "gfx/gpu_device_internal.h"
#include "gfx/spirv_precision.h"
#include "gfx/texture_decode.h"
#include "gfx/vulkan_enumerate.h"
#include "gfx/xr_images.h"
#include "gfx/xr_vulkan_version.h"
#include "hle/vulkan/timing.h"
#include "platform/profile.h"
#include "common/json.h"
#include "common/log.h"
#include "common/paths.h"
#include "xr/xr_images.h"
#include "gfx_test_support.h"
#include "fake_cpu.h"
#include "hle/egl/egl.h"

using namespace venture;
namespace {
// Drive registered HLE handlers using AAPCS64 X/V registers plus stack
// overflow.
template <class T>
std::uint64_t word(T v) {
  if constexpr (std::is_pointer_v<T>)
    return h2g(v);
  else
    return static_cast<std::uint64_t>(v);
}
template <class... A>
std::uint64_t call(const char* name, A... args) {
  auto* info = test::graphics_function(name);
  REQUIRE(info != nullptr);
  std::array<std::uint64_t, 8> gp{};
  std::array<double, 8> fp{};
  std::array<std::uint64_t, 32> stack{};
  unsigned x = 0, v = 0, s = 0;
  auto put = [&]<class T>(T value) {
    if constexpr (std::is_floating_point_v<T>) {
      auto bits = [&]() -> std::uint64_t {
        if constexpr (sizeof(T) == 4)
          return std::bit_cast<std::uint32_t>(value);
        else
          return std::bit_cast<std::uint64_t>(value);
      }();
      if (v < 8)
        fp[v++] = std::bit_cast<double>(bits);
      else
        stack[s++] = bits;
    } else {
      if (x < 8)
        gp[x++] = word(value);
      else
        stack[s++] = word(value);
    }
  };
  (put(args), ...);
  auto& thread = GuestThread::adopt_current();
  return thread.call(info->thunk, {{gp.data(), x}, {fp.data(), v}, {stack.data(), s}}).x0;
}
struct EglSession {
  EGLDisplay display{};
  EGLConfig config{};
  EGLContext context{};
  EGLSurface surface{};
  explicit EglSession(int version = 3, bool no_error = false, int context_minor = 0,
                      bool exact_version = false) {
    gfx::register_graphics_libraries();
    display = g2h(call("eglGetDisplay", 0));
    REQUIRE(display != nullptr);
    EGLint major{}, minor{};
    REQUIRE(call("eglInitialize", display, &major, &minor) == EGL_TRUE);
    CHECK(major == 1);
    const EGLint attributes[] = {EGL_SURFACE_TYPE,
                                 EGL_WINDOW_BIT,
                                 EGL_RENDERABLE_TYPE,
                                 EGL_OPENGL_ES3_BIT,
                                 EGL_RED_SIZE,
                                 8,
                                 EGL_GREEN_SIZE,
                                 8,
                                 EGL_BLUE_SIZE,
                                 8,
                                 EGL_ALPHA_SIZE,
                                 8,
                                 EGL_NONE};
    EGLint count{};
    REQUIRE(call("eglChooseConfig", display, attributes, &config, 1, &count) ==
            EGL_TRUE);
    REQUIRE(count == 1);
    std::vector<EGLint> ca = {EGL_CONTEXT_CLIENT_VERSION, version,
                             EGL_CONTEXT_PRIORITY_LEVEL_IMG,
                             EGL_CONTEXT_PRIORITY_HIGH_IMG,
                             EGL_CONTEXT_OPENGL_NO_ERROR_KHR,
                             no_error ? EGL_TRUE : EGL_FALSE};
    if (context_minor)
      ca.insert(ca.end(), {EGL_CONTEXT_MINOR_VERSION_KHR, context_minor});
    // EGL may satisfy a version request with a newer compatible context.
    // Only a negative-version fixture asks ANGLE for the exact version; this
    // host-only test query does not advertise an extra guest extension.
    if (exact_version) {
      const auto* extensions = gfx::angle_function<PFNEGLQUERYSTRINGPROC>(
          "eglQueryString")(display, EGL_EXTENSIONS);
      if (extensions && gfx::has_extension(extensions,
              "EGL_ANGLE_create_context_backwards_compatible"))
        ca.insert(ca.end(), {0x3483 /* EGL_CONTEXT_OPENGL_BACKWARDS_COMPATIBLE_ANGLE */, EGL_FALSE});
    }
    ca.push_back(EGL_NONE);
    context = g2h(call("eglCreateContext", display, config, 0, ca.data()));
    REQUIRE(context != nullptr);
    const EGLint pa[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    surface = g2h(call("eglCreatePbufferSurface", display, config, pa));
    REQUIRE(surface != nullptr);
    REQUIRE(call("eglMakeCurrent", display, surface, surface, context) ==
            EGL_TRUE);
  }
  ~EglSession() {
    call("eglMakeCurrent", display, 0, 0, 0);
    call("eglDestroySurface", display, surface);
    call("eglDestroyContext", display, context);
  }
};
bool have_angle() {
  if (!std::getenv("VENTURE_ANGLE_DIR")) {
    MESSAGE("Set VENTURE_ANGLE_DIR to run ANGLE hardware smoke tests");
    return false;
  }
  return true;
}
// ASTC specification C.2.24: LDR void-extent constant-color block, all extents
// ones, RGBA unsigned normalized 16-bit. Valid for every 2D LDR block
// footprint.
std::array<std::uint8_t, 16> constant_block(std::uint8_t r, std::uint8_t g,
                                            std::uint8_t b,
                                            std::uint8_t a = 255) {
  return {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
          r,    r,    g,    g,    b,    b,    a,    a};
}
std::array<std::uint8_t, 4> render_pixel(const char* fs, GLuint texture) {
  const char* vs =
      "#version 300 es\nvoid main(){ vec2 "
      "p=vec2((gl_VertexID<<1)&2,gl_VertexID&2); "
      "gl_Position=vec4(p*2.0-1.0,0,1); }";
  GLuint shaders[2]{};
  for (int i = 0; i < 2; ++i) {
    shaders[i] = static_cast<GLuint>(
        call("glCreateShader", i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER));
    auto source = i ? fs : vs;
    call("glShaderSource", shaders[i], 1, &source, 0);
    call("glCompileShader", shaders[i]);
    GLint ok{};
    call("glGetShaderiv", shaders[i], GL_COMPILE_STATUS, &ok);
    REQUIRE(ok);
  }
  auto program = static_cast<GLuint>(call("glCreateProgram"));
  for (auto shader : shaders) call("glAttachShader", program, shader);
  call("glLinkProgram", program);
  GLint linked{};
  call("glGetProgramiv", program, GL_LINK_STATUS, &linked);
  REQUIRE(linked);
  call("glUseProgram", program);
  GLuint output{}, fbo{};
  call("glGenTextures", 1, &output);
  call("glBindTexture", GL_TEXTURE_2D, output);
  call("glTexStorage2D", GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
  call("glGenFramebuffers", 1, &fbo);
  call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
  call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
       GL_TEXTURE_2D, output, 0);
  REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) ==
          GL_FRAMEBUFFER_COMPLETE);
  if (texture) {
    call("glBindTexture", GL_TEXTURE_2D, texture);
    call("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    call("glTexParameteri", GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  } else {
    call("glClearColor", 1.f, 0.f, 0.f, 1.f);
    call("glClear", GL_COLOR_BUFFER_BIT);
  }
  call("glViewport", 0, 0, 1, 1);
  call("glDrawArrays", GL_TRIANGLES, 0, 3);
  std::array<std::uint8_t, 4> pixel{};
  call("glReadPixels", 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
  CHECK(call("glGetError") == GL_NO_ERROR);
  call("glDeleteFramebuffers", 1, &fbo);
  call("glDeleteTextures", 1, &output);
  call("glUseProgram", 0);
  call("glDeleteProgram", program);
  for (auto shader : shaders) call("glDeleteShader", shader);
  return pixel;
}
std::array<std::uint8_t, 4> sample_texture(GLuint texture) {
  const char* fs =
      "#version 300 es\nprecision highp float; uniform sampler2D source; out "
      "vec4 color; void main(){color=texture(source,vec2(0.5));}";
  return render_pixel(fs, texture);
}
}  // namespace
TEST_CASE("GLES framebuffer fetch reads the previous offscreen color") {
  if (!have_angle()) return;
  EglSession egl;
  const auto pixel = render_pixel(
      "#version 300 es\n#extension GL_EXT_shader_framebuffer_fetch : require\n"
      "precision highp float; layout(location=0) inout vec4 color; void main(){color=color.grba;}", 0);
  CHECK(pixel == std::array<std::uint8_t, 4>{0, 255, 0, 255});
}
TEST_CASE("GLES buffer binding admission preserves validation and GPU write tracking") {
  if (!have_angle()) return;
  EglSession egl;
  GLuint buffer{};
  call("glGenBuffers", 1, &buffer);
  call("glBindBuffer", GL_ARRAY_BUFFER, buffer);
  call("glBufferData", GL_ARRAY_BUFFER, 128, 0, GL_DYNAMIC_DRAW);
  auto state = gfx::current_gl_state();
  REQUIRE(state);
  REQUIRE(state->extensions_ready);
  REQUIRE_FALSE(state->callback->guest_calls.load());
  auto& thread = GuestThread::adopt_current();
  for (const auto* name : {"glBindBuffer", "glBindBufferBase", "glBindBufferRange"}) {
    CAPTURE(name);
    const auto* info = test::graphics_function(name);
    REQUIRE(info);
    REQUIRE(info->execution == hle::Execution::InJitFp);
    REQUIRE(info->try_handler);
    test::FakeCpu cpu;
    cpu.set_x(0, GL_UNIFORM_BUFFER);
    const bool indexed = std::string_view(name) != "glBindBuffer";
    cpu.set_x(indexed ? 2 : 1, buffer);
    cpu.set_x(4, 128);
    hle::CallContext ctx(thread, cpu, *info);
    state->callback->guest_calls.store(true);
    const bool callback = info->try_handler(ctx);
    state->callback->guest_calls.store(false);
    CHECK_FALSE(callback);
    CHECK(info->try_handler(ctx));
    GLint bound = 0;
    call("glGetIntegerv", GL_UNIFORM_BUFFER_BINDING, &bound);
    CHECK(bound == GLint(buffer));
    CHECK(call("glGetError") == GL_NO_ERROR);
    std::binary_semaphore held(0), release(0);
    std::jthread owner([&] {
      std::lock_guard lock(state->buffers32->lock);
      held.release();
      release.try_acquire_for(std::chrono::seconds(5));
    });
    held.acquire();
    cpu.set_x(0, GL_UNIFORM_BUFFER);
    CHECK(info->try_handler(ctx));
    for (auto target : {GL_PIXEL_PACK_BUFFER, GL_TRANSFORM_FEEDBACK_BUFFER,
                        GL_SHADER_STORAGE_BUFFER, GL_ATOMIC_COUNTER_BUFFER}) {
      cpu.set_x(0, target);
      CHECK_FALSE(info->try_handler(ctx));
    }
    release.release();
    owner.join();
    cpu.set_x(0, 0xdead);
    CHECK(info->try_handler(ctx));
    CHECK(call("glGetError") == GL_INVALID_ENUM);
  }
  CHECK_FALSE(state->buffers32->data.at(buffer).gpu_writable);
  auto* info = test::graphics_function("glBindBuffer");
  test::FakeCpu cpu;
  cpu.set_x(0, GL_PIXEL_PACK_BUFFER);
  cpu.set_x(1, buffer);
  hle::CallContext ctx(thread, cpu, *info);
  CHECK(info->try_handler(ctx));
  CHECK(state->buffers32->data.at(buffer).gpu_writable);
  CHECK(call("glGetError") == GL_NO_ERROR);
  call("glDeleteBuffers", 1, &buffer);
}

TEST_CASE("GLES maps reuse successful store replacements and query uncertain bindings") {
  if (!have_angle()) return;
  EglSession egl;
  GLuint buffer{};
  call("glGenBuffers", 1, &buffer);
  call("glBindBuffer", GL_ARRAY_BUFFER, buffer);
  auto state = gfx::current_gl_state();
  REQUIRE(state);
  auto& group = *state->buffers32;
  CHECK(state->buffer_storage == gfx::has_extension(state->extension_string, "GL_EXT_buffer_storage"));
  const std::array<GLuint, 4> values{1, 2, 3, 4};
  call("glBufferData", GL_ARRAY_BUFFER, sizeof(values), values.data(), GL_STREAM_DRAW);
  REQUIRE(call("glGetError") == GL_NO_ERROR);
  auto& record = group.data.at(buffer);
  CHECK(record.size == sizeof(values));
  CHECK(record.usage == GL_STREAM_DRAW);
  call("glBufferData", GL_ARRAY_BUFFER, -1, 0, GL_DYNAMIC_DRAW);
  CHECK(call("glGetError") == GL_INVALID_VALUE);
  CHECK(record.size < 0);
  auto* data = g2h<GLuint>(call("glMapBufferOES", GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES));
  REQUIRE(data);
  CHECK(group.mappings.at(buffer)->length == sizeof(values));
  data[0] = 99;
  REQUIRE(call("glUnmapBufferOES", GL_ARRAY_BUFFER) == GL_TRUE);
  CHECK(record.size == sizeof(values));
  CHECK(record.usage == GL_STREAM_DRAW);
  call("glBufferData", GL_ARRAY_BUFFER, 2 * sizeof(values), 0, GL_DYNAMIC_DRAW);
  REQUIRE(call("glGetError") == GL_NO_ERROR);
  CHECK(record.size == 2 * sizeof(values));
  CHECK(record.usage == GL_DYNAMIC_DRAW);
  REQUIRE(call("glMapBufferOES", GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES));
  CHECK(group.mappings.at(buffer)->length == 2 * sizeof(values));
  CHECK(group.mappings.at(buffer)->emulated);
  REQUIRE(call("glUnmapBufferOES", GL_ARRAY_BUFFER) == GL_TRUE);

  state->callback->guest_calls.store(true);
  call("glBufferData", GL_ARRAY_BUFFER, sizeof(values), values.data(), GL_DYNAMIC_DRAW);
  state->callback->guest_calls.store(false);
  CHECK(record.size < 0);
  REQUIRE(call("glMapBufferOES", GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES));
  CHECK(group.mappings.at(buffer)->length == sizeof(values));
  REQUIRE(call("glUnmapBufferOES", GL_ARRAY_BUFFER) == GL_TRUE);

  // A deleted name retained by a second context can refer to two stores.
  group.retired_buffer_names.insert(buffer);
  call("glBufferData", GL_ARRAY_BUFFER, sizeof(values), values.data(), GL_STATIC_DRAW);
  CHECK(record.size < 0);
  REQUIRE(call("glMapBufferOES", GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES));
  CHECK_FALSE(group.mappings.at(buffer)->emulated);
  CHECK(group.mappings.at(buffer)->length == sizeof(values));
  REQUIRE(call("glUnmapBufferOES", GL_ARRAY_BUFFER) == GL_TRUE);
  CHECK(call("glGetError") == GL_NO_ERROR);
  call("glDeleteBuffers", 1, &buffer);
}

TEST_CASE("GLES maps keep immutable stores on native mappings") {
  if (!have_angle()) return;
  EglSession egl;
  auto state = gfx::current_gl_state();
  REQUIRE(state);
  if (!state->buffer_storage) return;
  GLuint buffer{};
  call("glGenBuffers", 1, &buffer);
  call("glBindBuffer", GL_ARRAY_BUFFER, buffer);
  const std::array<GLuint, 4> values{1, 2, 3, 4};
  call("glBufferStorageEXT", GL_ARRAY_BUFFER, sizeof(values), values.data(), GL_MAP_WRITE_BIT);
  REQUIRE(call("glGetError") == GL_NO_ERROR);
  for (int pass = 0; pass < 2; ++pass) {
    REQUIRE(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, sizeof(values), GL_MAP_WRITE_BIT));
    CHECK_FALSE(state->buffers32->mappings.at(buffer)->emulated);
    REQUIRE(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  }
  call("glBufferData", GL_ARRAY_BUFFER, 64, 0, GL_DYNAMIC_DRAW);
  CHECK(call("glGetError") == GL_INVALID_OPERATION);
  CHECK(state->buffers32->data.at(buffer).size < 0);
  call("glDeleteBuffers", 1, &buffer);
}

TEST_CASE("GLES maps reuse a spare shadow across names and reset the entire mapping") {
  if (!have_angle()) return;
  EglSession egl;
  auto state = gfx::current_gl_state();
  REQUIRE(state);
  auto& group = *state->buffers32;
  GLuint names[2]{};
  call("glGenBuffers", 2, names);
  call("glBindBuffer", GL_ARRAY_BUFFER, names[0]);
  call("glBufferData", GL_ARRAY_BUFFER, 1024, 0, GL_STREAM_DRAW);
  auto address = call("glMapBufferRange", GL_ARRAY_BUFFER, 16, 128,
                      GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
  REQUIRE(address);
  std::memset(g2h(address), 0xff, 128);
  REQUIRE(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  CHECK(group.mappings.empty());
  CHECK(group.emulated_maps.load() == 0);
  CHECK(group.spare_bytes == 4096);
  call("glBindBuffer", GL_ARRAY_BUFFER, names[1]);
  call("glBufferData", GL_ARRAY_BUFFER, 64, 0, GL_DYNAMIC_DRAW);
  auto again = call("glMapBufferRange", GL_ARRAY_BUFFER, 0, 64,
                    GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
  REQUIRE(again == address);
  CHECK(group.spare_bytes == 0);
  CHECK(group.mappings.size() == 1);
  const auto& mapping = *group.mappings.at(names[1]);
  CHECK(mapping.offset == 0);
  CHECK(mapping.length == 64);
  CHECK(mapping.size == 64);
  CHECK(mapping.usage == GL_DYNAMIC_DRAW);
  CHECK(mapping.access == (GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT));
  CHECK(mapping.host == nullptr);
  CHECK(mapping.emulated);
  CHECK(*g2h<std::uint8_t>(again) == 0);
  CHECK(*g2h<std::uint8_t>(again + 63) == 0);
  call("glBufferData", GL_ARRAY_BUFFER, 256, 0, GL_STATIC_DRAW);
  CHECK(group.mappings.empty());
  CHECK(group.emulated_maps.load() == 0);
  CHECK(group.spare_bytes == 4096);
  CHECK(call("glGetError") == GL_NO_ERROR);
  call("glDeleteBuffers", 2, names);
}

TEST_CASE("GLES shadow maps preserve data and report mapping state with native validity fallback") {
  if (!have_angle()) return;
  EglSession egl;
  GLuint buffer{};
  call("glGenBuffers", 1, &buffer);
  call("glBindBuffer", GL_ARRAY_BUFFER, buffer);
  const std::array<GLuint, 4> initial{11, 22, 33, 44};
  call("glBufferData", GL_ARRAY_BUFFER, sizeof(initial), initial.data(), GL_DYNAMIC_DRAW);
  auto &buffers = *gfx::current_gl_state()->buffers32;
  auto *seed = g2h<GLuint>(call("glMapBufferOES", GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES));
  REQUIRE(seed); REQUIRE_FALSE(buffers.mappings.at(buffer)->emulated);
  REQUIRE(call("glUnmapBufferOES", GL_ARRAY_BUFFER) == GL_TRUE);
  auto *pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 4, 8, GL_MAP_WRITE_BIT));
  REQUIRE(pointer);
  REQUIRE(buffers.mappings.at(buffer)->emulated);
  GLint host_mapped = GL_TRUE;
  gfx::angle_function<PFNGLGETBUFFERPARAMETERIVPROC>("glGetBufferParameteriv")(
      GL_ARRAY_BUFFER, GL_BUFFER_MAPPED, &host_mapped);
  CHECK(host_mapped == GL_FALSE); // No ANGLE map or submit-and-wait.
  pointer[0] = 77; // Leave the second word unwritten.
  for (auto [pname, expected] : {std::pair{GL_BUFFER_MAPPED, 1},
       {GL_BUFFER_ACCESS_FLAGS, int(GL_MAP_WRITE_BIT)}, {GL_BUFFER_MAP_OFFSET, 4}, {GL_BUFFER_MAP_LENGTH, 8}}) {
    GLint value = -1;
    call("glGetBufferParameteriv", GL_ARRAY_BUFFER, pname, &value);
    CHECK(value == expected);
    GLint64 wide = -1;
    call("glGetBufferParameteri64v", GL_ARRAY_BUFFER, pname, &wide);
    CHECK(wide == expected);
  }
  void *reported = nullptr;
  call("glGetBufferPointerv", GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER, &reported);
  CHECK(reported == pointer);
  CHECK(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, 4, GL_MAP_WRITE_BIT) == 0);
  CHECK(call("glGetError") == GL_INVALID_OPERATION);
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, sizeof(initial), GL_MAP_READ_BIT));
  REQUIRE(pointer);
  CHECK(pointer[0] == 11); CHECK(pointer[1] == 77); CHECK(pointer[2] == 33); CHECK(pointer[3] == 44);
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  for (auto pname : {GL_BUFFER_MAPPED, GL_BUFFER_ACCESS_FLAGS, GL_BUFFER_MAP_OFFSET, GL_BUFFER_MAP_LENGTH}) {
    GLint value = -1; call("glGetBufferParameteriv", GL_ARRAY_BUFFER, pname, &value); CHECK(value == 0);
  }
  reported = pointer;
  call("glGetBufferPointerv", GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER, &reported);
  CHECK(reported == nullptr);
  for (auto [offset, length, access, error] : {
       std::tuple{std::int64_t(-1), std::int64_t(4), GLbitfield(GL_MAP_WRITE_BIT), GLenum(GL_INVALID_VALUE)},
       {12, 8, GL_MAP_WRITE_BIT, GL_INVALID_VALUE}, {0, 0, GL_MAP_WRITE_BIT, GL_INVALID_OPERATION},
       {0, 4, 0, GL_INVALID_OPERATION}, {0, 4, 0x10000, GL_INVALID_VALUE},
       {0, 4, GL_MAP_READ_BIT | GL_MAP_INVALIDATE_RANGE_BIT, GL_INVALID_OPERATION}}) {
    CHECK(call("glMapBufferRange", GL_ARRAY_BUFFER, offset, length, access) == 0);
    CHECK(call("glGetError") == error);
    CHECK(call("glGetError") == GL_NO_ERROR);
  }
  call("glBindBuffer", GL_ARRAY_BUFFER, 0);
  CHECK(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, 4, GL_MAP_WRITE_BIT) == 0);
  CHECK(call("glGetError") == GL_INVALID_OPERATION);
  CHECK(call("glGetError") == GL_NO_ERROR);
  call("glBindBuffer", GL_ARRAY_BUFFER, buffer);
  // NULL stores receive a real initial value, retaining bytes that an OES
  // write-only map leaves untouched after a partial SubData update.
  call("glBufferData", GL_ARRAY_BUFFER, 8, 0, GL_DYNAMIC_DRAW);
  GLuint update = 71;
  call("glBufferSubData", GL_ARRAY_BUFFER, 4, 4, &update);
  pointer = g2h<GLuint>(call("glMapBufferOES", GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES));
  REQUIRE(pointer); REQUIRE(buffers.mappings.at(buffer)->emulated);
  CHECK(pointer[0] == 0); CHECK(pointer[1] == 71);
  pointer[0] = 17;
  CHECK(call("glUnmapBufferOES", GL_ARRAY_BUFFER) == GL_TRUE);
  pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, 8, GL_MAP_READ_BIT));
  REQUIRE(pointer); CHECK(pointer[0] == 17); CHECK(pointer[1] == 71);
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  // BufferData updates the cached size, and an invalidated whole map
  // uploads after orphaning while retaining the original usage hint.
  call("glBufferData", GL_ARRAY_BUFFER, 8, 0, GL_STREAM_DRAW);
  CHECK(buffers.data.at(buffer).size == 8);
  pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, 8,
      GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT));
  REQUIRE(pointer); REQUIRE(buffers.mappings.at(buffer)->emulated);
  pointer[0] = 55; pointer[1] = 66;
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  pointer = g2h<GLuint>(call("glMapBufferOES", GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES));
  REQUIRE(pointer); REQUIRE(buffers.mappings.at(buffer)->emulated);
  GLint oes_access = 0;
  call("glGetBufferParameteriv", GL_ARRAY_BUFFER, GL_BUFFER_ACCESS_OES, &oes_access);
  CHECK(oes_access == GL_WRITE_ONLY_OES);
  pointer[0] = 99;
  CHECK(call("glUnmapBufferOES", GL_ARRAY_BUFFER) == GL_TRUE);
  pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, 8, GL_MAP_READ_BIT));
  REQUIRE(pointer); CHECK(pointer[0] == 99); CHECK(pointer[1] == 66);
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  CHECK(call("glGetError") == GL_NO_ERROR);
  // A GL command issued during an emulated map must retain native validation.
  pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, 8, GL_MAP_WRITE_BIT));
  REQUIRE(pointer); REQUIRE(buffers.mappings.at(buffer)->emulated);
  call("glBindBuffer", GL_PIXEL_PACK_BUFFER, buffer);
  call("glReadPixels", 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, 0);
  CHECK(call("glGetError") == GL_INVALID_OPERATION);
  REQUIRE_FALSE(buffers.mappings.at(buffer)->emulated);
  gfx::angle_function<PFNGLGETBUFFERPARAMETERIVPROC>("glGetBufferParameteriv")(
      GL_PIXEL_PACK_BUFFER, GL_BUFFER_MAPPED, &host_mapped);
  CHECK(host_mapped == GL_TRUE);
  CHECK(call("glUnmapBuffer", GL_PIXEL_PACK_BUFFER) == GL_TRUE);
  CHECK(buffers.emulated_maps.load() == 0);
  call("glBindBuffer", GL_PIXEL_PACK_BUFFER, 0);
  // A GPU-writable binding makes the CPU copy unprovable, even if the
  // buffer is later rebound to ARRAY_BUFFER: the native map remains in use.
  call("glBindBuffer", GL_PIXEL_PACK_BUFFER, buffer);
  call("glBindBuffer", GL_ARRAY_BUFFER, buffer);
  call("glBufferData", GL_ARRAY_BUFFER, sizeof(initial), initial.data(), GL_DYNAMIC_DRAW);
  pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, sizeof(initial), GL_MAP_WRITE_BIT));
  REQUIRE(pointer); REQUIRE_FALSE(buffers.mappings.at(buffer)->emulated);
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, sizeof(initial),
      GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT));
  REQUIRE(pointer); REQUIRE_FALSE(buffers.mappings.at(buffer)->emulated);
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  CHECK(call("glGetError") == GL_NO_ERROR);
  call("glBindBuffer", GL_PIXEL_PACK_BUFFER, 0);
  call("glDeleteBuffers", 1, &buffer);
}
TEST_CASE("GLES streaming maps keep no CPU mirror until a map preserves unwritten bytes") {
  if (!have_angle()) return;
  EglSession egl;
  GLuint buffer{};
  call("glGenBuffers", 1, &buffer);
  call("glBindBuffer", GL_ARRAY_BUFFER, buffer);
  const std::array<GLuint, 4> initial{11, 22, 33, 44};
  call("glBufferData", GL_ARRAY_BUFFER, sizeof(initial), initial.data(), GL_STREAM_DRAW);
  auto &buffers = *gfx::current_gl_state()->buffers32;
  // Whole-buffer discarding maps, as engines stream per-frame vertices: each
  // upload is emulated and none is copied into a mirror.
  for (GLuint frame = 0; frame < 3; ++frame) {
    auto *pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, sizeof(initial),
        GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT));
    REQUIRE(pointer); REQUIRE(buffers.mappings.at(buffer)->emulated);
    for (GLuint i = 0; i < 4; ++i) pointer[i] = 100 * (frame + 1) + i;
    CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
    CHECK_FALSE(buffers.data.at(buffer).preserving_maps);
    CHECK_FALSE(buffers.data.at(buffer).contents_known);
    CHECK(buffers.data.at(buffer).contents.empty());
  }
  // The first map that keeps unwritten bytes has no mirror to start from, so
  // it maps natively; the bytes it leaves alone are still the last upload's.
  auto *pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 4, 4, GL_MAP_WRITE_BIT));
  REQUIRE(pointer); REQUIRE_FALSE(buffers.mappings.at(buffer)->emulated);
  pointer[0] = 7;
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  CHECK(buffers.data.at(buffer).preserving_maps);
  // From then on the buffer is mirrored as before: a full discarding upload
  // seeds the mirror, and the next preserving map is emulated over it.
  pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, sizeof(initial),
      GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT));
  REQUIRE(pointer); REQUIRE(buffers.mappings.at(buffer)->emulated);
  for (GLuint i = 0; i < 4; ++i) pointer[i] = 500 + i;
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  CHECK(buffers.data.at(buffer).contents_known);
  pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 8, 4, GL_MAP_WRITE_BIT));
  REQUIRE(pointer); REQUIRE(buffers.mappings.at(buffer)->emulated);
  pointer[0] = 9;
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  pointer = g2h<GLuint>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, sizeof(initial), GL_MAP_READ_BIT));
  REQUIRE(pointer);
  CHECK(pointer[0] == 500); CHECK(pointer[1] == 501); CHECK(pointer[2] == 9); CHECK(pointer[3] == 503);
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  CHECK(call("glGetError") == GL_NO_ERROR);
  call("glDeleteBuffers", 1, &buffer);
}
TEST_CASE("GLES program cache keys distinguish shader initialization on the same renderer") {
  constexpr auto version = "OpenGL ES 3.2 (ANGLE)";
  constexpr auto init = "forceInitShaderVariables";
  const auto key = gfx::host_gl_version(version, "GPU A", init);
  CHECK(key != gfx::host_gl_version(version, "GPU A", {}));
  CHECK(key != gfx::host_gl_version(version, "GPU B", init));
  CHECK(key.starts_with(version));
}
TEST_CASE("gfx ANGLE binary cache identity and UE4 stereo framebuffer replay") {
  if (!have_angle()) return;
  EglSession egl;
  // Tales uses a signed counter and an accumulator before assigning either.
  // Bound this fixture independently so a regression cannot hang the GPU.
  const char* sources[] = {
      "#version 300 es\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,"
      "gl_VertexID&2);gl_Position=vec4(p*2.0-1.0,0.5,1);}",
      "#version 300 es\nprecision highp float;uniform vec4 eyeColor;"
      "out vec4 color;void main(){highp int tap;vec4 sum;"
      "for(int n=0;n<4;++n){if(tap>=4)break;sum+=eyeColor*0.25;++tap;}"
      "color=tap==4?sum:vec4(0.0);}"};
  GLuint shaders[2]{};
  const auto original = static_cast<GLuint>(call("glCreateProgram"));
  call("glProgramParameteri", original, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
  for (unsigned i = 0; i < 2; ++i) {
    shaders[i] = static_cast<GLuint>(
        call("glCreateShader", i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER));
    call("glShaderSource", shaders[i], 1, &sources[i], 0);
    call("glCompileShader", shaders[i]);
    GLint compiled{};
    call("glGetShaderiv", shaders[i], GL_COMPILE_STATUS, &compiled);
    REQUIRE(compiled);
    call("glAttachShader", original, shaders[i]);
  }
  call("glLinkProgram", original);
  GLint linked{}, length{};
  call("glGetProgramiv", original, GL_LINK_STATUS, &linked);
  REQUIRE(linked);
  call("glGetProgramiv", original, GL_PROGRAM_BINARY_LENGTH, &length);
  REQUIRE(length > 16);
  std::vector<unsigned char> binary(length);
  GLenum format{};
  GLsizei written{};
  call("glGetProgramBinary", original, length, &written, &format, binary.data());
  REQUIRE(written > 16);
  binary.resize(written);

  // ANGLE Program.cpp serializes a 16-byte source compatibility ID first.
  // With compressProgramBinaryBlob it wraps the payload in Program.h's
  // 16-byte ANGL header and gzip. Downstream Vulkan patches change this ID
  // even when the upstream git revision (formerly all GL_VERSION identified)
  // stays fixed. A driver's public cache key must change with that ID.
  std::array<char, 16> compatibility{};
  std::uint32_t magic{};
  std::memcpy(&magic, binary.data(), sizeof(magic));
  if (magic == 0x414e474c) {
    z_stream stream{};
    REQUIRE(inflateInit2(&stream, MAX_WBITS + 16) == Z_OK);
    stream.next_in = binary.data() + 16;
    stream.avail_in = static_cast<uInt>(binary.size() - 16);
    stream.next_out = reinterpret_cast<Bytef*>(compatibility.data());
    stream.avail_out = static_cast<uInt>(compatibility.size());
    const auto result = inflate(&stream, Z_NO_FLUSH);
    CHECK((result == Z_OK || result == Z_STREAM_END));
    CHECK(stream.total_out == compatibility.size());
    CHECK(inflateEnd(&stream) == Z_OK);
  } else {
    std::memcpy(compatibility.data(), binary.data(), compatibility.size());
  }
  const std::string_view version(
      g2h<const char>(call("glGetString", GL_VERSION)));
  INFO(version);
  INFO(std::string_view(compatibility.data(), compatibility.size()));
  CHECK(version.find(std::string_view(compatibility.data(), compatibility.size())) !=
        std::string_view::npos);
  // ANGLE accepts binaries made without local initialization. UE4 must see
  // a different cache key even when ANGLE and the GPU driver are unchanged.
  const auto raw = gfx::angle_function<PFNGLGETSTRINGPROC>("glGetString");
  const auto* driver_version = reinterpret_cast<const char*>(raw(GL_VERSION));
  const auto* renderer = reinterpret_cast<const char*>(raw(GL_RENDERER));
  CHECK(version == gfx::host_gl_version(driver_version, renderer, "forceInitShaderVariables"));

  // Replay the observed Vader path: cached program, ordinary packed 2D eye
  // texture, reversed depth (clear 0 / GEQUAL), and depth/stencil discard.
  // It does not use a multiview framebuffer or implicit MSAA resolve.
  const auto program = static_cast<GLuint>(call("glCreateProgram"));
  call("glProgramBinary", program, format, binary.data(), written);
  call("glGetProgramiv", program, GL_LINK_STATUS, &linked);
  REQUIRE(linked);
  call("glDeleteProgram", original);
  for (auto shader : shaders) call("glDeleteShader", shader);
  call("glUseProgram", program);
  const auto color = static_cast<GLint>(call("glGetUniformLocation", program, "eyeColor"));
  REQUIRE(color >= 0);
  GLuint textures[2]{}, fbo{}, vao{}, indices{};
  call("glGenTextures", 2, textures);
  for (unsigned i = 0; i < 2; ++i) {
    call("glBindTexture", GL_TEXTURE_2D, textures[i]);
    call("glTexStorage2D", GL_TEXTURE_2D, 1, i ? GL_DEPTH24_STENCIL8 : GL_RGBA8, 16, 8);
  }
  call("glGenFramebuffers", 1, &fbo);
  call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
  call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
       GL_TEXTURE_2D, textures[0], 0);
  call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
       GL_TEXTURE_2D, textures[1], 0);
  REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  const GLfloat black[] = {0, 0, 0, 1};
  call("glClearBufferfv", GL_COLOR, 0, black);
  call("glDepthMask", GL_TRUE);
  call("glClearBufferfi", GL_DEPTH_STENCIL, 0, 0.0f, 0);
  call("glEnable", GL_DEPTH_TEST);
  call("glDepthFunc", GL_GEQUAL);
  call("glGenVertexArrays", 1, &vao);
  call("glBindVertexArray", vao);
  call("glGenBuffers", 1, &indices);
  call("glBindBuffer", GL_ELEMENT_ARRAY_BUFFER, indices);
  const GLushort triangle[] = {0, 1, 2};
  call("glBufferData", GL_ELEMENT_ARRAY_BUFFER, sizeof(triangle), triangle, GL_STATIC_DRAW);
  for (unsigned eye = 0; eye < 2; ++eye) {
    call("glViewport", eye * 8, 0, 8, 8);
    call("glUniform4f", color, eye ? 0.0f : 1.0f, eye ? 1.0f : 0.0f, 0.0f, 1.0f);
    call("glDrawElements", GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
  }
  const GLenum discarded[] = {GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT};
  call("glDiscardFramebufferEXT", GL_FRAMEBUFFER, 2, discarded);
  for (unsigned eye = 0; eye < 2; ++eye) {
    std::array<GLubyte, 4> pixel{};
    call("glReadPixels", eye * 8 + 4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    CHECK(pixel[0] == (eye ? 0 : 255));
    CHECK(pixel[1] == (eye ? 255 : 0));
    CHECK(pixel[2] == 0);
    CHECK(pixel[3] == 255);
  }
  CHECK(call("glGetError") == GL_NO_ERROR);
  call("glDeleteBuffers", 1, &indices);
  call("glDeleteVertexArrays", 1, &vao);
  call("glDeleteFramebuffers", 1, &fbo);
  call("glDeleteTextures", 2, textures);
  call("glUseProgram", 0);
  call("glDeleteProgram", program);
}
TEST_CASE("gfx ANGLE out of memory and context loss are logged; embedded fixtures keep running") {
  // A dedicated worker ends with status 1 on context loss (device lost); an
  // embedded fixture only logs, so both calls must return here.
  REQUIRE_FALSE(venture::terminal_guest_process_exit());
  gfx::note_angle_gl_error(GL_INVALID_OPERATION, "test");
  gfx::note_angle_gl_error(GL_OUT_OF_MEMORY, "test");
  gfx::note_angle_gl_error(GL_CONTEXT_LOST, "test");
  gfx::note_angle_gl_error(GL_CONTEXT_LOST, "test");
  if (!std::getenv("VENTURE_GLES_MAX_SAMPLES")) CHECK(gfx::guest_max_samples() == 4);
}
TEST_CASE("gfx ASTC every LDR footprint and sRGB decode plus cache integrity") {
  const auto block = constant_block(37, 83, 171, 209);
  for (std::uint32_t base : {0x93B0u, 0x93D0u})
    for (std::uint32_t i = 0; i < 14; ++i) {
      gfx::AstcFormat format{};
      REQUIRE(gfx::astc_format(base + i, format));
      auto decoded = gfx::decode_astc(base + i, format.block_width,
                                      format.block_height, 1, block);
      REQUIRE(decoded.size() == format.block_width * format.block_height * 4);
      for (std::size_t p = 0; p < decoded.size(); p += 4) {
        CHECK(decoded[p] == 37);
        CHECK(decoded[p + 1] == 83);
        CHECK(decoded[p + 2] == 171);
        CHECK(decoded[p + 3] == 209);
      }
    }
  CHECK_THROWS(gfx::decode_astc(0x93B0, 4, 4, 1, std::span(block).first(15)));
  std::vector<std::uint8_t> packed(16 * 16 * 16 * 2);
  for (std::size_t i = 0; i < packed.size(); i += 16)
    std::copy(block.begin(), block.end(), packed.begin() + i);
  auto large = gfx::decode_astc(0x93B0, 64, 64, 2, packed);
  std::vector<std::uint8_t> expected(64 * 64 * 2 * 4);
  for (std::size_t i = 0; i < expected.size(); i += 4) {
    expected[i] = 37;
    expected[i + 1] = 83;
    expected[i + 2] = 171;
    expected[i + 3] = 209;
  }
  CHECK(large == expected);
  auto cache =
      std::filesystem::temp_directory_path() /
      ("Venture-gfx-test-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(cache);
  // One-file-per-mip entries of earlier builds are removed.
  { std::ofstream old(cache / "old.rgba", std::ios::binary); old << "old"; }
  auto first = gfx::decode_astc(0x93B0, 4, 4, 1, block, cache);
  CHECK(gfx::decode_astc(0x93B0, 4, 4, 1, block, cache) == first);
  gfx::flush_texture_caches();
  CHECK(!std::filesystem::exists(cache / "old.rgba"));
  const auto pack = cache / "textures.vtx";
  REQUIRE(std::filesystem::exists(pack));
  const auto packed_size = std::filesystem::file_size(pack);
  CHECK(packed_size > first.size());
  CHECK(gfx::decode_astc(0x93B0, 4, 4, 1, block, cache) == first);
  gfx::flush_texture_caches();
  // A hit appends nothing.
  CHECK(std::filesystem::file_size(pack) == packed_size);
  {
    // A corrupt record decodes again and is stored again.
    std::fstream corrupt(pack, std::ios::binary | std::ios::in | std::ios::out);
    corrupt.seekp(static_cast<std::streamoff>(packed_size - 4));
    corrupt.write("bad!", 4);
  }
  CHECK(gfx::decode_astc(0x93B0, 4, 4, 1, block, cache) == first);
  gfx::flush_texture_caches();
  CHECK(std::filesystem::file_size(pack) > packed_size);
  // A directory beyond MAX_PATH still decodes (it may only read its pack).
  const auto long_cache = cache / std::string(80, 'a') / std::string(80, 'b') / std::string(80, 'c');
  REQUIRE((long_cache / "textures.vtx").native().size() > 260);
  CHECK(gfx::decode_astc(0x93B0, 4, 4, 1, block, long_cache) == first);
  gfx::flush_texture_caches();
  CHECK(gfx::decode_astc(0x93B0, 4, 4, 1, block, long_cache) == first);
  // A cache directory that is a file must not prevent decoding.
  auto unavailable = cache / "unavailable";
  { std::ofstream out(unavailable); out << "file"; }
  CHECK(gfx::decode_astc(0x93B0, 4, 4, 1, block, unavailable) == first);
  gfx::flush_texture_caches();
  // This directory is exclusively created by the test, below
  // temp_directory_path.
  std::filesystem::remove_all(cache);
}
TEST_CASE("gfx shared Vulkan instance treats an XR runtime's maximum version as tested, not binding") {
  constexpr std::uint64_t xr_1_0 = std::uint64_t{1} << 48, xr_1_1 = xr_1_0 | std::uint64_t{1} << 32,
                          xr_1_3 = xr_1_0 | std::uint64_t{3} << 32, xr_1_4 = xr_1_0 | std::uint64_t{4} << 32;
  CHECK(gfx::xr_to_vulkan_version(xr_1_3 | 7) == VK_API_VERSION_1_3);
  CHECK(gfx::xr_to_vulkan_version(VK_API_VERSION_1_3) == 0);  // Vulkan-packed: major 0 as an XrVersion
  CHECK(gfx::vulkan_major_minor(VK_MAKE_API_VERSION(0, 1, 3, 250)) == VK_API_VERSION_1_3);
  CHECK(gfx::vulkan_version_text(VK_API_VERSION_1_1) == "1.1");
  CHECK(gfx::xr_version_text(xr_1_1 | 2) == "1.1.2");
  CHECK(gfx::xr_version_text(0x403000) == "0x403000");
  SUBCASE("within the range: requested as asked") {
    auto plan = gfx::plan_xr_vulkan_version(VK_API_VERSION_1_3, xr_1_0, xr_1_4, VK_API_VERSION_1_1);
    CHECK(plan.api_version == VK_API_VERSION_1_3);
    CHECK_FALSE(plan.above_tested_max);
    CHECK(plan.retry_version == 0);
    // Patch levels never exceed a maximum.
    plan = gfx::plan_xr_vulkan_version(VK_MAKE_API_VERSION(0, 1, 4, 300), xr_1_0, xr_1_4, VK_API_VERSION_1_1);
    CHECK_FALSE(plan.above_tested_max);
  }
  SUBCASE("below the minimum: raised to it") {
    auto plan = gfx::plan_xr_vulkan_version(VK_API_VERSION_1_0, xr_1_1, xr_1_4, VK_API_VERSION_1_0);
    CHECK(plan.api_version == VK_API_VERSION_1_1);
    plan = gfx::plan_xr_vulkan_version(0, 0, 0, 0);
    CHECK(plan.api_version == VK_API_VERSION_1_0);
  }
  SUBCASE("above the tested maximum: tried as asked, retried at the maximum") {
    // ANGLE asks 1.3 of a runtime tested up to 1.1 (formerly VK_ERROR_INCOMPATIBLE_DRIVER without asking it).
    auto plan = gfx::plan_xr_vulkan_version(VK_API_VERSION_1_3, xr_1_0, xr_1_1, VK_API_VERSION_1_1);
    CHECK(plan.api_version == VK_API_VERSION_1_3);
    CHECK(plan.above_tested_max);
    CHECK(plan.retry_version == VK_API_VERSION_1_1);
    // A maximum below the caller's floor is still tried as asked, with no retry.
    plan = gfx::plan_xr_vulkan_version(VK_API_VERSION_1_1, xr_1_0, xr_1_0, VK_API_VERSION_1_1);
    CHECK(plan.api_version == VK_API_VERSION_1_1);
    CHECK(plan.above_tested_max);
    CHECK(plan.retry_version == 0);
  }
  SUBCASE("unusable bounds are ignored") {
    // Vulkan-packed or zero values decode to no version; a maximum below the minimum is inconsistent.
    for (auto [min, max] : {std::pair<std::uint64_t, std::uint64_t>{VK_API_VERSION_1_0, VK_API_VERSION_1_3}, {0, 0},
                            {xr_1_3, xr_1_1}}) {
      auto plan = gfx::plan_xr_vulkan_version(VK_API_VERSION_1_3, min, max, VK_API_VERSION_1_1);
      CHECK(plan.api_version == VK_API_VERSION_1_3);
      CHECK_FALSE(plan.above_tested_max);
      CHECK(plan.max_version == 0);
    }
  }
}
TEST_CASE("gfx Vulkan enumerations retry a changing count and accept VK_INCOMPLETE's entries") {
  // A fake vkEnumeratePhysicalDevices whose device list changes between calls,
  // as a hybrid laptop's loader did when a GPU appeared or vanished.
  struct Fake {
    std::vector<std::vector<int>> lists;  // the list each count+fill pair sees, last one repeats
    std::size_t calls = 0;
    VkResult error = VK_SUCCESS;
    VkResult operator()(std::uint32_t* count, int* out) {
      const auto& list = lists[std::min(calls++ / 2, lists.size() - 1)];
      if (error != VK_SUCCESS) return error;
      if (!out) {
        *count = static_cast<std::uint32_t>(list.size());
        return VK_SUCCESS;
      }
      const auto n = std::min<std::size_t>(*count, list.size());
      std::copy_n(list.begin(), n, out);
      *count = static_cast<std::uint32_t>(n);
      return n < list.size() ? VK_INCOMPLETE : VK_SUCCESS;
    }
  };
  std::vector<int> out{99};
  SUBCASE("a stable list is complete in one pass") {
    Fake fake{{{1, 2}}};
    CHECK(gfx::enumerate_vulkan(out, std::ref(fake)) == VK_SUCCESS);
    CHECK(out == std::vector<int>{1, 2});
    CHECK(fake.calls == 2);
  }
  SUBCASE("a list that grew before the fill is retried until it holds") {
    // Count 1, fill sees 2 (VK_INCOMPLETE); the retry counts 2 and fills 2.
    Fake fake{{{1, 2}}};
    bool grew = false;
    auto growing = [&](std::uint32_t* count, int* p) {
      if (!p && !grew) {
        grew = true;
        *count = 1;
        ++fake.calls;
        return VK_SUCCESS;
      }
      return fake(count, p);
    };
    CHECK(gfx::enumerate_vulkan(out, growing) == VK_SUCCESS);
    CHECK(out == std::vector<int>{1, 2});
  }
  SUBCASE("a list that shrank before the fill keeps only the written entries") {
    Fake fake{{{1, 2, 3}}};
    bool shrank = false;
    auto shrinking = [&](std::uint32_t* count, int* p) {
      if (p && !shrank) {
        shrank = true;
        *count = 1;  // the fill wrote fewer than counted, with VK_SUCCESS
        p[0] = 7;
        return VK_SUCCESS;
      }
      return fake(count, p);
    };
    CHECK(gfx::enumerate_vulkan(out, shrinking) == VK_SUCCESS);
    CHECK(out == std::vector<int>{7});
  }
  SUBCASE("a count that never settles is accepted after the bounded retries") {
    // Every count call sees n entries and every fill n + 1, as a loader that
    // always lists one more device on the fill than on the count.
    std::uint32_t n = 0, counts = 0;
    auto changing = [&](std::uint32_t* count, int* p) {
      if (!p) {
        *count = ++n;
        ++counts;
        return VK_SUCCESS;
      }
      for (std::uint32_t i = 0; i < *count; ++i) p[i] = static_cast<int>(10 * n + i);
      return VK_INCOMPLETE;
    };
    CHECK(gfx::enumerate_vulkan(out, changing) == VK_INCOMPLETE);
    CHECK(counts == static_cast<std::uint32_t>(gfx::vulkan_enumeration_attempts));
    // The last fill's entries, all of them valid.
    std::vector<int> last;
    for (std::uint32_t i = 0; i < n; ++i) last.push_back(static_cast<int>(10 * n + i));
    CHECK(out == last);
  }
  SUBCASE("errors return nothing") {
    Fake fake{{{1}}, 0, VK_ERROR_INITIALIZATION_FAILED};
    CHECK(gfx::enumerate_vulkan(out, std::ref(fake)) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(out.empty());
  }
  SUBCASE("an empty list needs no fill call") {
    Fake fake{{{}}};
    CHECK(gfx::enumerate_vulkan(out, std::ref(fake)) == VK_SUCCESS);
    CHECK(out.empty());
    CHECK(fake.calls == 1);
  }
  SUBCASE("structures start from the given blank entry") {
    std::vector<VkQueueFamilyProperties2> families;
    auto query = [](std::uint32_t* count, VkQueueFamilyProperties2* p) {
      if (p) CHECK(p[0].sType == VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2);
      *count = 1;
      return VK_SUCCESS;
    };
    CHECK(gfx::enumerate_vulkan(families, query, VkQueueFamilyProperties2{VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2}) ==
          VK_SUCCESS);
    REQUIRE(families.size() == 1);
  }
  SUBCASE("the callee half reports VK_INCOMPLETE only for a short array") {
    const std::vector<int> values{1, 2, 3};
    std::uint32_t count = 0;
    CHECK(gfx::fill_vulkan_enumeration(values, &count, static_cast<int*>(nullptr)) == VK_SUCCESS);
    CHECK(count == 3);
    std::array<int, 3> filled{};
    count = 2;
    CHECK(gfx::fill_vulkan_enumeration(values, &count, filled.data()) == VK_INCOMPLETE);
    CHECK(count == 2);
    count = 3;
    CHECK(gfx::fill_vulkan_enumeration(values, &count, filled.data()) == VK_SUCCESS);
    CHECK(filled == std::array<int, 3>{1, 2, 3});
  }
}
TEST_SUITE_BEGIN("gpu");
TEST_CASE("gfx desktop multisample-to-texture resolves antialiased guest eye buffers") {
  if (!have_angle()) return;
  EglSession egl;
  const auto* extensions = g2h<const char>(call("glGetString", GL_EXTENSIONS));
  REQUIRE(extensions);
  REQUIRE(gfx::has_extension(extensions, "GL_EXT_multisampled_render_to_texture"));
  REQUIRE(call("eglGetProcAddress", "glFramebufferTexture2DMultisampleEXT") != 0);
  GLuint texture{}, fbo{};
  call("glGenTextures", 1, &texture);
  call("glBindTexture", GL_TEXTURE_2D, texture);
  call("glTexStorage2D", GL_TEXTURE_2D, 1, GL_RGBA8, 16, 16);
  call("glGenFramebuffers", 1, &fbo);
  call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
  call("glFramebufferTexture2DMultisampleEXT", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0, 4);
  REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  const char* sources[]{
      "#version 300 es\nvoid main(){vec2 p[3]=vec2[](vec2(-1,-1),vec2(1,-1),vec2(-1,1));gl_Position=vec4(p[gl_VertexID],0,1);}",
      "#version 300 es\nprecision highp float;out vec4 color;void main(){color=vec4(1,1,1,1);}"};
  GLuint shaders[2];
  auto program = call("glCreateProgram");
  for (int i = 0; i < 2; ++i) {
    shaders[i] = static_cast<GLuint>(call("glCreateShader", i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER));
    call("glShaderSource", shaders[i], 1, &sources[i], 0);
    call("glCompileShader", shaders[i]);
    GLint compiled{}; call("glGetShaderiv", shaders[i], GL_COMPILE_STATUS, &compiled);
    REQUIRE(compiled);
    call("glAttachShader", program, shaders[i]);
  }
  call("glLinkProgram", program);
  GLint linked{}; call("glGetProgramiv", program, GL_LINK_STATUS, &linked); REQUIRE(linked);
  call("glUseProgram", program);
  call("glViewport", 0, 0, 16, 16);
  call("glClearColor", 0.f, 0.f, 0.f, 1.f);
  call("glClear", GL_COLOR_BUFFER_BIT);
  call("glDrawArrays", GL_TRIANGLES, 0, 3);
  // Binding a different framebuffer triggers the EXT implicit texture resolve.
  call("glBindFramebuffer", GL_FRAMEBUFFER, 0);
  call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
  call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  std::array<unsigned char, 16*16*4> pixels{};
  call("glReadPixels", 0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
  CHECK(call("glGetError") == GL_NO_ERROR);
  CHECK(pixels[0] == 255);
  CHECK(pixels[(16*16-1)*4] == 0);
  unsigned partial = 0;
  for (std::size_t i = 0; i < pixels.size(); i += 4) partial += pixels[i] > 0 && pixels[i] < 255;
  CHECK(partial >= 12);
  call("glBindFramebuffer", GL_FRAMEBUFFER, 0);
  call("glDeleteFramebuffers", 1, &fbo);
  call("glDeleteTextures", 1, &texture);
  call("glUseProgram", 0);
  call("glDeleteProgram", program);
  for (auto shader : shaders) call("glDeleteShader", shader);
}
TEST_CASE("gfx packed vertex texture samples retain low bits through conversion to uint") {
  std::vector<std::uint32_t> module{
      0x07230203, 0x10000, 0, 40, 0,
      0x5000f, 0, 1, 0x6e69616d, 0, // vertex entry point
      0x30047, 10, 0,               // RelaxedPrecision on the sample
      0x30047, 11, 0,               // unrelated relaxed value
      0x70058, 2, 10, 3, 4, 2, 5,  // OpImageSampleExplicitLod
      0x4006d, 6, 12, 10};          // OpConvertFToU
  std::vector<std::uint32_t> out;
  CHECK_FALSE(venture::gfx::promote_relaxed_precision(module, out));
  module.insert(module.end(), {0x500c7, 6, 13, 12, 7}); // OpBitwiseAnd
  REQUIRE(venture::gfx::promote_relaxed_precision(module, out));
  auto expected = module;
  expected.erase(expected.begin() + 10, expected.begin() + 13);
  CHECK(out == expected);
  module[6] = 4; // fragment shader
  CHECK_FALSE(venture::gfx::promote_relaxed_precision(module, out));
}
TEST_CASE("gfx relaxed SPIR-V promotes vector magnitudes") {
  constexpr std::uint32_t relaxed = 0;
  auto op = [](std::uint32_t code, std::initializer_list<std::uint32_t> operands) {
    std::vector<std::uint32_t> words{std::uint32_t(operands.size() + 1) << 16 | code};
    words.insert(words.end(), operands);
    return words;
  };
  std::vector<std::uint32_t> module{0x07230203, 0x10000, 0, 40, 0};
  auto add = [&](std::vector<std::uint32_t> words) { module.insert(module.end(), words.begin(), words.end()); };
  // OpExtInstImport %1 "GLSL.std.450"
  std::uint32_t name[4]{};
  std::memcpy(name, "GLSL.std.450", 12);
  add(op(11, {1, name[0], name[1], name[2], name[3]}));
  for (std::uint32_t id : {10u, 11u, 12u, 13u, 14u, 15u, 16u, 17u}) add(op(71, {id, relaxed}));
  add(op(71, {18, 1}));                // a decoration other than RelaxedPrecision stays
  add(op(129, {2, 10, 3, 4}));         // %10 = OpFSub: stays fp16
  add(op(12, {2, 11, 1, 66, 10}));     // %11 = Length %10
  add(op(148, {2, 12, 10, 10}));       // %12 = OpDot %10 %10
  add(op(12, {2, 13, 1, 31, 12}));     // %13 = Sqrt %12
  add(op(12, {2, 14, 1, 31, 10}));     // %14 = Sqrt %10: not a magnitude
  add(op(12, {2, 15, 1, 69, 10}));     // %15 = Normalize %10
  add(op(12, {2, 16, 1, 67, 10, 10})); // %16 = Distance %10 %10
  add(op(133, {2, 17, 11, 11}));       // %17 = OpFMul of the length: stays fp16
  std::vector<std::uint32_t> out;
  REQUIRE(venture::gfx::promote_relaxed_precision(module, out));
  std::set<std::uint32_t> still;
  for (std::size_t i = 5; i < out.size(); i += out[i] >> 16)
    if ((out[i] & 0xffff) == 71 && out[i + 2] == relaxed) still.insert(out[i + 1]);
  CHECK(still == std::set<std::uint32_t>{10, 14, 17});
  CHECK(out.size() == module.size() - 5 * 3);
  // Nothing to promote, or not SPIR-V: the module is used as it is.
  std::vector<std::uint32_t> plain(module.begin(), module.begin() + 5);
  CHECK_FALSE(venture::gfx::promote_relaxed_precision(plain, out));
  CHECK_FALSE(venture::gfx::promote_relaxed_precision(std::vector<std::uint32_t>{1, 2, 3}, out));
}
TEST_CASE("gfx a failed shader compile or program link the game reads back is logged with its info log") {
  // Unreal quits on a failed bound shader state without writing the reason
  // anywhere Venture sees (Espire 1 on Linux), so the status query logs it.
  if (!have_angle()) return;
  EglSession egl;
  const auto previous_log = log::file();
  const auto log_path = std::filesystem::temp_directory_path() / "venture-gles-build-failure.log";
  std::filesystem::remove(log_path);
  log::set_file(paths::utf8(log_path));
  const char* vs = "#version 300 es\nout vec4 v;void main(){v=vec4(1);gl_Position=vec4(0);}";
  const char* fs = "#version 300 es\nprecision mediump float;flat in ivec4 v;out vec4 c;void main(){c=vec4(v);}";
  const char* broken = "#version 300 es\nvoid main(){undeclared_name=1;}";
  GLuint shaders[3];
  const char* sources[]{vs, fs, broken};
  GLint compiled[3]{};
  for (int i = 0; i < 3; ++i) {
    shaders[i] = static_cast<GLuint>(call("glCreateShader", i == 1 ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER));
    call("glShaderSource", shaders[i], 1, &sources[i], 0);
    call("glCompileShader", shaders[i]);
    call("glGetShaderiv", shaders[i], GL_COMPILE_STATUS, &compiled[i]);
  }
  CHECK(compiled[0]);
  CHECK(compiled[1]);
  CHECK_FALSE(compiled[2]);
  // The varying's type differs between the stages, which fails the link.
  const auto program = static_cast<GLuint>(call("glCreateProgram"));
  call("glAttachShader", program, shaders[0]);
  call("glAttachShader", program, shaders[1]);
  call("glLinkProgram", program);
  GLint linked = GL_TRUE;
  call("glGetProgramiv", program, GL_LINK_STATUS, &linked);
  CHECK_FALSE(linked);
  log::flush();
  log::set_file(previous_log);
  const auto text = paths::read(log_path);
  std::filesystem::remove(log_path);
  CHECK(text.find(std::format("Shader compile {} failed: ", shaders[2])) != std::string::npos);
  CHECK(text.find("undeclared_name") != std::string::npos);
  CHECK(text.find(std::format("Program link {} failed: ", program)) != std::string::npos);
  call("glDeleteProgram", program);
  for (auto shader : shaders) call("glDeleteShader", shader);
}
TEST_CASE("gfx mediump shader math keeps the range Quest games rely on") {
  // UE4 materials fade by length() of a mediump world offset in centimetres.
  // Run as fp16 on a desktop GPU, the squared length overflows past 2.56 m
  // (First Contact drew everything farther away untextured). Vector
  // magnitudes are computed at full precision (gfx/spirv_precision.h).
  if (!have_angle()) return;
  EglSession egl;
  const char* sources[]{
      "#version 300 es\nvoid main(){vec2 p[3]=vec2[](vec2(-1,-1),vec2(3,-1),vec2(-1,3));gl_Position=vec4(p[gl_VertexID],0,1);}",
      "#version 300 es\nprecision mediump float;uniform float d;out vec4 color;"
      "void main(){float l=length(vec3(d,d,0.0));color=vec4(abs(l-d*1.41421356)<d*0.01?1.0:0.0,0,0,1);}"};
  GLuint shaders[2];
  auto program = static_cast<GLuint>(call("glCreateProgram"));
  for (int i = 0; i < 2; ++i) {
    shaders[i] = static_cast<GLuint>(call("glCreateShader", i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER));
    call("glShaderSource", shaders[i], 1, &sources[i], 0);
    call("glCompileShader", shaders[i]);
    GLint compiled{}; call("glGetShaderiv", shaders[i], GL_COMPILE_STATUS, &compiled);
    REQUIRE(compiled);
    call("glAttachShader", program, shaders[i]);
  }
  call("glLinkProgram", program);
  GLint linked{}; call("glGetProgramiv", program, GL_LINK_STATUS, &linked); REQUIRE(linked);
  call("glUseProgram", program);
  GLuint texture{}, fbo{};
  call("glGenTextures", 1, &texture);
  call("glBindTexture", GL_TEXTURE_2D, texture);
  call("glTexStorage2D", GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
  call("glGenFramebuffers", 1, &fbo);
  call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
  call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  call("glViewport", 0, 0, 1, 1);
  const auto location = static_cast<GLint>(call("glGetUniformLocation", program, "d"));
  REQUIRE(location >= 0);
  for (float d : {100.f, 300.f, 2000.f}) {
    CAPTURE(d);
    call("glUniform1f", location, d);
    call("glDrawArrays", GL_TRIANGLES, 0, 3);
    std::array<std::uint8_t, 4> pixel{};
    call("glReadPixels", 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    CHECK(pixel[0] == 255);
  }
  CHECK(call("glGetError") == GL_NO_ERROR);
  call("glBindFramebuffer", GL_FRAMEBUFFER, 0);
  call("glDeleteFramebuffers", 1, &fbo);
  call("glDeleteTextures", 1, &texture);
  call("glUseProgram", 0);
  call("glDeleteProgram", program);
  for (auto shader : shaders) call("glDeleteShader", shader);
}
TEST_CASE(
    "gfx EGL GLES HLE renders reads back validates and reverses debug "
    "callback") {
  if (!have_angle()) return;
  EglSession egl;
  if (const auto* dump = std::getenv("VENTURE_GFX_PROCS_OUT"))
    test::dump_graphics_functions(dump);
  call("glClearColor", 0.25f, 0.5f, 0.75f, 1.0f);
  call("glClear", GL_COLOR_BUFFER_BIT);
  std::array<std::uint8_t, 4> pixel{};
  call("glReadPixels", 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
  CHECK(pixel[0] == 64);
  CHECK(pixel[1] >= 127);
  CHECK(pixel[1] <= 128);
  CHECK(pixel[2] == 191);
  CHECK(pixel[3] == 255);
  CHECK(call("glGetError") == GL_NO_ERROR);
  auto thunk = call("eglGetProcAddress", "glClearColor");
  CHECK(thunk != 0);
  CHECK(thunk != h2g(gfx::angle_proc("glClearColor")));
  // Host entry points resolve once by name, from any copy of the name.
  const std::string clear_color = "glClearColor";
  CHECK(gfx::angle_proc(clear_color.c_str()) == gfx::angle_proc("glClearColor"));
  CHECK(gfx::angle_proc("eglGetError") != nullptr);
  CHECK(gfx::angle_proc("glDoesNotExistVenture") == nullptr);
  CHECK(gfx::angle_proc("glDoesNotExistVenture") == nullptr);
  CHECK(call("eglGetProcAddress", "glDoesNotExistVenture") == 0);
  CHECK(call("eglGetProcAddress", "glImportMemoryFdEXT") == 0);
  GLint n{};
  call("glGetIntegerv", GL_NUM_EXTENSIONS, &n);
  CHECK(n > 0);
  const auto* all = g2h<const char>(call("glGetString", GL_EXTENSIONS));
  REQUIRE(all);
  for (GLint i = 0; i < n; ++i) {
    const auto* ext = g2h<const char>(call("glGetStringi", GL_EXTENSIONS, i));
    CHECK(gfx::has_extension(all, ext));
    CHECK((!std::string_view(ext).starts_with("GL_ANGLE_") ||
           std::string_view(ext) == "GL_ANGLE_multiview_multisample"));
  }
  CHECK(call("glGetStringi", GL_EXTENSIONS, n) == 0);
  CHECK(call("glGetError") == GL_INVALID_VALUE);
  call("glEnable", GL_DEBUG_OUTPUT);
  call("glEnable", GL_DEBUG_OUTPUT_SYNCHRONOUS);
  call("glDebugMessageCallback", test::graphics_callback(), 0xabcdefu);
  call("glDebugMessageControlKHR", GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0,
       0, GL_TRUE);
  call("glDebugMessageInsertKHR", GL_DEBUG_SOURCE_APPLICATION,
       GL_DEBUG_TYPE_MARKER, 17, GL_DEBUG_SEVERITY_NOTIFICATION, -1,
       "Venture callback test");
  auto callback = test::last_graphics_callback();
  CHECK(callback.function == test::graphics_callback());
  REQUIRE(callback.arguments.size() == 7);
  CHECK(callback.arguments[2] == 17);
  CHECK(callback.arguments[6] == 0xabcdefu);
  void* ptr{};
  call("glGetPointerv", GL_DEBUG_CALLBACK_FUNCTION, &ptr);
  CHECK(h2g(ptr) == test::graphics_callback());
  void* host_callback{};
  void* host_user{};
  auto host_query =
      gfx::angle_function<PFNGLGETPOINTERVKHRPROC>("glGetPointervKHR");
  host_query(GL_DEBUG_CALLBACK_FUNCTION, &host_callback);
  host_query(GL_DEBUG_CALLBACK_USER_PARAM, &host_user);
  test::GraphicsCallback from_worker;
  std::thread worker([&] {
    CHECK(GuestThread::current() == nullptr);
    reinterpret_cast<GLDEBUGPROCKHR>(host_callback)(
        GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, 29,
        GL_DEBUG_SEVERITY_NOTIFICATION, 6, "worker", host_user);
    CHECK(GuestThread::current() != nullptr);
    from_worker = test::last_graphics_callback();
  });
  worker.join();
  CHECK(from_worker.function == test::graphics_callback());
  CHECK(from_worker.arguments[2] == 29);
  call("glDebugMessageCallback", 0, 0);
  CHECK(call("eglSwapBuffers", egl.display, egl.surface) == EGL_TRUE);
  CHECK(gfx::egl_frame_count() > 0);
  CHECK(call("eglDestroyContext", egl.display, 0x1234) == EGL_FALSE);
  CHECK(call("eglGetError") == EGL_BAD_CONTEXT);
  CHECK(call("eglGetError") == EGL_SUCCESS);
  // A successful call clears an earlier, unread failure (EGL 1.5 3.1).
  CHECK(call("eglDestroyContext", egl.display, 0x1234) == EGL_FALSE);
  EGLint red{};
  CHECK(call("eglGetConfigAttrib", egl.display, egl.config, EGL_RED_SIZE, &red) == EGL_TRUE);
  CHECK(call("eglGetError") == EGL_SUCCESS);
  CHECK(call("eglCreateImageKHR", egl.display, egl.context,
             EGL_NATIVE_BUFFER_ANDROID, 0, 0) == 0);
  CHECK(call("eglGetError") == EGL_BAD_PARAMETER);
  auto* window = android::create_native_window(32, 24);
  auto ws = g2h(
      call("eglCreateWindowSurface", egl.display, egl.config, h2g(window), 0));
  REQUIRE(ws);
  GLint width{};
  CHECK(call("eglQuerySurface", egl.display, ws, EGL_WIDTH, &width) ==
        EGL_TRUE);
  CHECK(width == 32);
  CHECK(window->refs == 2);
  CHECK(call("eglDestroySurface", egl.display, ws) == EGL_TRUE);
  CHECK(window->refs == 1);
  android::release(window);
  auto sync = g2h(call("eglCreateSyncKHR", egl.display, EGL_SYNC_FENCE_KHR, 0));
  REQUIRE(sync);
  CHECK(call("eglClientWaitSyncKHR", egl.display, sync,
             EGL_SYNC_FLUSH_COMMANDS_BIT_KHR,
             EGL_FOREVER_KHR) == EGL_CONDITION_SATISFIED_KHR);
  CHECK(call("eglDestroySyncKHR", egl.display, sync) == EGL_TRUE);
  std::thread render_thread([&] {
    CHECK(call("eglGetCurrentContext") == 0);
    const EGLint attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    auto context = g2h(
        call("eglCreateContext", egl.display, egl.config, egl.context, attrs));
    const EGLint surface_attrs[] = {EGL_WIDTH, 2, EGL_HEIGHT, 2, EGL_NONE};
    auto surface = g2h(call("eglCreatePbufferSurface", egl.display, egl.config,
                            surface_attrs));
    CHECK(call("eglMakeCurrent", egl.display, surface, surface, context) ==
          EGL_TRUE);
    call("glClearColor", 1.0f, 0.0f, 0.0f, 1.0f);
    call("glClear", GL_COLOR_BUFFER_BIT);
    std::array<std::uint8_t, 4> color{};
    call("glReadPixels", 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, color.data());
    CHECK(color[0] == 255);
    call("eglReleaseThread");
    call("eglDestroySurface", egl.display, surface);
    call("eglDestroyContext", egl.display, context);
  });
  render_thread.join();
  CHECK(call("eglGetCurrentContext") == h2g(egl.context));
}
namespace {
// Reference BC7 mode 6 decode of one block (texel order row-major).
std::array<std::uint8_t, 64> decode_bc7_mode6(const std::uint8_t* block) {
  unsigned position = 0;
  auto bits = [&](unsigned count) {
    unsigned value = 0;
    for (unsigned i = 0; i < count; ++i, ++position)
      value |= unsigned(block[position / 8] >> (position % 8) & 1) << i;
    return value;
  };
  REQUIRE(bits(7) == 64);
  unsigned e[2][4];
  for (int c = 0; c < 4; ++c) {
    e[0][c] = bits(7);
    e[1][c] = bits(7);
  }
  const unsigned p0 = bits(1), p1 = bits(1);
  constexpr unsigned weights[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
  std::array<std::uint8_t, 64> out{};
  for (unsigned i = 0; i < 16; ++i) {
    const unsigned w = weights[bits(i ? 4 : 3)];
    for (int c = 0; c < 4; ++c) {
      const unsigned a = e[0][c] * 2 + p0, b = e[1][c] * 2 + p1;
      out[i * 4 + c] = std::uint8_t((a * (64 - w) + b * w + 32) >> 6);
    }
  }
  return out;
}
}  // namespace
TEST_CASE("gfx BC7 encode keeps gradients close and cutout alpha exact") {
  // 6x6: partial blocks repeat the edge texels.
  const unsigned w = 6, h = 6;
  std::vector<std::uint8_t> rgba(w * h * 4 * 2);
  for (unsigned layer = 0; layer < 2; ++layer)
    for (unsigned y = 0; y < h; ++y)
      for (unsigned x = 0; x < w; ++x) {
        auto* t = &rgba[((layer * h + y) * w + x) * 4];
        // Slice 0: an opaque gradient along one color line; slice 1: one color
        // under a binary cutout. Mode 6 fits one line per block.
        t[0] = std::uint8_t(layer ? 180 : (x + y) * 20);
        t[1] = std::uint8_t(layer ? 40 : 200 - (x + y) * 15);
        t[2] = 90;
        t[3] = !layer || (x + y) % 3 ? 255 : 0;
      }
  auto blocks = gfx::encode_bc7(w, h, 2, rgba);
  REQUIRE(blocks.size() == 4 * 2 * 16);
  for (unsigned layer = 0; layer < 2; ++layer)
    for (unsigned b = 0; b < 4; ++b) {
      auto texels = decode_bc7_mode6(&blocks[(layer * 4 + b) * 16]);
      for (unsigned i = 0; i < 16; ++i) {
        const unsigned x = (b % 2) * 4 + i % 4, y = (b / 2) * 4 + i / 4;
        if (x >= w || y >= h) continue;
        const auto* t = &rgba[((layer * h + y) * w + x) * 4];
        CHECK(texels[i * 4 + 3] == t[3]);
        // Colors under alpha 0 are free; visible ones stay close.
        if (t[3])
          for (int c = 0; c < 3; ++c) CHECK(std::abs(int(texels[i * 4 + c]) - int(t[c])) <= 6);
      }
    }
  CHECK_THROWS(gfx::encode_bc7(4, 4, 1, std::span(rgba).first(10)));
  // The transcode matches decode-then-encode, and its cache returns the same.
  const auto block = constant_block(37, 83, 171, 209);
  const auto expected = gfx::encode_bc7(4, 4, 1, gfx::decode_astc(0x93B0, 4, 4, 1, block));
  CHECK(gfx::transcode_astc_bc7(0x93B0, 4, 4, 1, block) == expected);
  auto cache = std::filesystem::temp_directory_path() /
               ("Venture-bc7-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  CHECK(gfx::transcode_astc_bc7(0x93B0, 4, 4, 1, block, cache) == expected);
  CHECK(gfx::transcode_astc_bc7(0x93B0, 4, 4, 1, block, cache) == expected);
  gfx::flush_texture_caches();
  CHECK(std::filesystem::exists(cache / "textures.vtx"));
  std::error_code ec;
  std::filesystem::remove_all(cache, ec);
}
TEST_CASE("gfx ASTC to BC7 keeps partial block rows and array slices in order") {
  auto check = [](unsigned format, unsigned w, unsigned h, unsigned layers) {
    std::vector<std::uint8_t> blocks(gfx::astc_size(format, w, h, layers));
    for (std::size_t i = 0; i < blocks.size() / 16; ++i) {
      const auto block = constant_block(std::uint8_t(i), std::uint8_t(i >> 8),
                                        std::uint8_t(i >> 16), i % 3 ? 255 : 0);
      std::copy(block.begin(), block.end(), blocks.data() + i * 16);
    }
    const auto expected = gfx::encode_bc7(w, h, layers, gfx::decode_astc(format, w, h, layers, blocks));
    CHECK(gfx::transcode_astc_bc7(format, w, h, layers, blocks) == expected);
  };
  // Just over 8 MiB of pixels. The 5x5 and 4x4 grids meet every 20 rows.
  check(0x93B2, 2051, 1031, 1);
  // A final partial batch of sRGB 6x6 layers.
  check(0x93D4, 257, 259, 33);
}
TEST_CASE("gfx BC7 uniform blocks match edge padding and preserve isolated cutouts") {
  std::array<std::uint8_t, 64> rgba{};
  for (unsigned alpha = 0; alpha < 256; ++alpha) {
    const std::array<std::uint8_t, 4> color{
        std::uint8_t(255 - alpha), std::uint8_t(alpha * 37), 171, std::uint8_t(alpha)};
    for (unsigned i = 0; i < 16; ++i)
      std::copy(color.begin(), color.end(), rgba.data() + i * 4);
    // A one-pixel block goes through the general edge-replication path.
    CHECK(gfx::encode_bc7(4, 4, 1, rgba) == gfx::encode_bc7(1, 1, 1, color));
  }
  for (unsigned i = 0; i < 16; ++i) {
    auto cutout = rgba;
    cutout[4 * i + 3] = 0;
    auto block = gfx::encode_bc7(4, 4, 1, cutout);
    auto decoded = decode_bc7_mode6(block.data());
    for (unsigned j = 0; j < 16; ++j) CHECK(decoded[4 * j + 3] == (i == j ? 0 : 255));
  }
}
TEST_CASE("gfx ASTC upload queue observes completions and retries partial sweeps") {
  const auto block = constant_block(31, 63, 127);
  const auto before = gfx::astc_job_completions();
  auto job = gfx::start_astc_job(0x93B0, 4, 4, 1, {block.begin(), block.end()}, {}, false);
  REQUIRE(gfx::finish_astc_job(*job).size() == 64);
  CHECK(gfx::astc_job_completions() > before);

  // Share the completed image for accounting. Control readiness independently
  // of worker timing to exercise out-of-order retirement and budget cuts.
  gfx::TextureGroup group;
  auto enqueue = [&](GLuint name, GLint level) {
    gfx::PendingUpload u{};
    u.texture = name;
    u.level = level;
    u.job = job;
    group.enqueue(std::move(u));
  };
  enqueue(1, 0);
  enqueue(2, 1);
  enqueue(1, 2);
  enqueue(3, 3);
  CHECK(group.pending_bytes == 256);
  std::array<bool, 7> ready{false, true, true, false, true, true, true};
  std::vector<GLint> submitted;
  std::uint64_t completed = 3;
  unsigned probes = 0;
  bool finish_during_scan = false;
  auto sweep = [&](unsigned budget) {
    group.drain_ready(completed, [&](const gfx::PendingUpload& u) {
      ++probes;
      const bool done = ready[u.level];
      if (finish_during_scan && u.level == 3) {
        ready[3] = true;
        ++completed;
        finish_during_scan = false;
      }
      return done;
    }, [&](auto& it) {
      gfx::PendingUpload u;
      it = group.take(it, u);
      submitted.push_back(u.level);
      if (u.level == 5) enqueue(5, 6);  // A reentrant upload invalidates the iterator.
      return --budget != 0;
    });
  };
  sweep(8);
  CHECK((submitted == std::vector<GLint>{1}));
  CHECK(group.pending_textures.at(1) == 2);
  const auto scanned = probes;
  for (int i = 0; i < 100; ++i) sweep(8);
  CHECK(probes == scanned);

  enqueue(4, 4);  // Already finished when inserted, same completion count.
  sweep(8);
  CHECK((submitted == std::vector<GLint>{1, 4}));
  ready[0] = true;
  ++completed;
  sweep(1);
  CHECK((submitted == std::vector<GLint>{1, 4, 0}));
  finish_during_scan = true;
  sweep(8);  // No new completion at entry. The previous sweep ran out of time.
  CHECK((submitted == std::vector<GLint>{1, 4, 0, 2}));
  CHECK(group.pending_count.load() == 1);
  CHECK(group.pending_bytes == 64);
  sweep(8);
  CHECK((submitted == std::vector<GLint>{1, 4, 0, 2, 3}));
  enqueue(5, 5);
  sweep(8);
  CHECK(group.pending_count.load() == 1);
  sweep(8);
  CHECK((submitted == std::vector<GLint>{1, 4, 0, 2, 3, 5, 6}));
  CHECK(group.pending.empty());
  CHECK(group.pending_textures.empty());
  CHECK(group.pending_bytes == 0);
  CHECK(group.pending_count.load() == 0);
}

TEST_CASE("gfx ASTC upload queue checks sampling per context and per binding") {
  const auto block = constant_block(31, 63, 127);
  auto job = gfx::start_astc_job(0x93B0, 4, 4, 1, {block.begin(), block.end()}, {}, false);
  REQUIRE(gfx::finish_astc_job(*job).size() == 64);
  gfx::GlContextState first, second;
  second.textures = first.textures;
  auto& group = *first.textures;
  auto queue = [&](GLuint name) {
    gfx::PendingUpload u;
    u.texture = name;
    u.job = job;
    group.enqueue(std::move(u));
  };
  auto sweep = [&](std::uint64_t completed) {
    group.drain_ready(completed, [](const auto&) { return false; }, [](auto&) { return false; });
  };
  first.active_texture_unit = 7;
  first.bind_texture_unit(2, 8);
  second.bind_texture_unit(3, 9);
  queue(9);
  CHECK_FALSE(first.uploads_idle(false, 0));
  sweep(0);
  CHECK(first.uploads_idle(false, 0));  // A clear samples nothing.
  CHECK_FALSE(first.uploads_idle(true, 0));
  CHECK(first.pending_bindings().empty());
  CHECK(first.uploads_idle(true, 0));
  CHECK_FALSE(second.uploads_idle(true, 0));
  CHECK(second.pending_bindings() == std::vector<GLuint>{9});
  CHECK_FALSE(second.uploads_idle(true, 0));

  first.bind_texture_unit(2, 8);
  CHECK(first.uploads_idle(true, 0));
  CHECK_FALSE(first.uploads_idle(true, 1));
  sweep(1);
  CHECK(first.uploads_idle(true, 1));
  first.active_texture_unit = 0;
  first.bind_texture_unit(0, 9);
  CHECK_FALSE(first.uploads_idle(true, 1));
  CHECK(first.pending_bindings() == std::vector<GLuint>{9});
  first.bind_texture_unit(0, 0);
  CHECK(first.pending_bindings().empty());
  CHECK(first.uploads_idle(true, 1));

  first.bind_texture_unit(0, 17);
  CHECK(first.uploads_idle(true, 1));
  first.bind_texture_unit(0, 9);
  first.bind_texture_unit(1, 18);
  CHECK_FALSE(first.uploads_idle(true, 1));
  CHECK(first.pending_bindings() == std::vector<GLuint>{9});
  first.bind_texture_unit(0, 0);
  CHECK(first.pending_bindings().empty());
  CHECK(first.uploads_idle(true, 1));

  // Another context queues an upload for the texture on unit 7.
  queue(8);
  CHECK_FALSE(first.uploads_idle(false, 1));
  sweep(1);
  CHECK_FALSE(first.uploads_idle(true, 1));
  CHECK(first.pending_bindings() == std::vector<GLuint>{8});
  gfx::PendingUpload u;
  group.take(std::prev(group.pending.end()), u);
  CHECK(first.pending_bindings().empty());
  CHECK(first.uploads_idle(true, 1));
  CHECK_FALSE(second.uploads_idle(true, 1));
  queue(8);  // Deletion followed by name reuse must also wake this context.
  CHECK(first.pending_bindings() == std::vector<GLuint>{8});
}

TEST_CASE("gfx ASTC upload queue binding benchmark" * doctest::skip()) {
  const auto block = constant_block(0, 32, 64);
  auto job = gfx::start_astc_job(0x93B0, 4, 4, 1, {block.begin(), block.end()}, {}, false);
  REQUIRE(gfx::finish_astc_job(*job).size() == 64);
  const auto host = platform::profile_current_thread();
  constexpr unsigned draws = 65536;
  for (unsigned count : {1u, 8u, 32u}) {
    gfx::GlContextState state;
    auto& group = *state.textures;
    for (unsigned i = 0; i < 64; ++i) {
      gfx::PendingUpload u;
      u.texture = i + 1;
      u.job = job;
      group.enqueue(std::move(u));
    }
    for (unsigned i = 0; i < count; ++i) {
      state.active_texture_unit = i;
      state.bind_texture_unit(0, 100 + i);
    }
    group.drain_ready(0, [](const auto&) { return false; }, [](auto&) { return false; });
    for (unsigned period : {draws, 64u, 1u}) {
      for (int sample = -1; sample < 7; ++sample) {
        state.bind_texture_unit(0, 149);
        REQUIRE(state.pending_bindings().empty());
        unsigned checks = 0, pending = 0;
        std::uint64_t begin{}, end{};
        const bool timed = platform::profile_cpu_time(host, begin);
        const auto start = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < draws; ++i) {
          if (!(i & (period - 1))) state.bind_texture_unit(0, 150 + ((i / period) & 1));
          if (!state.uploads_idle(true, 0)) {
            ++checks;
            pending += !state.pending_bindings().empty();
          }
        }
        const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
        const auto cpu = timed && platform::profile_cpu_time(host, end) && end >= begin ?
            static_cast<double>(end - begin) / draws : -1.0;
        REQUIRE(pending == 0);
        REQUIRE(checks == 0);  // Each change binds one unrelated texture.
        if (sample >= 0)
          std::printf("ASTCBIND %u %u %d %u %u %.3f %.3f\n", count, period, sample, draws,
                      checks, elapsed.count() / draws, cpu);
      }
    }
  }
}

TEST_CASE("gfx ASTC upload queue polling benchmark" * doctest::skip()) {
  const auto block = constant_block(0, 32, 64);
  auto job = gfx::start_astc_job(0x93B0, 4, 4, 1, {block.begin(), block.end()}, {}, false);
  REQUIRE(gfx::finish_astc_job(*job).size() == 64);
  const auto host = platform::profile_current_thread();
  // Independent unfinished textures. Vary how often another job completes.
  std::atomic<bool> done{false};
  std::atomic<std::uint64_t> completions{0};
  for (unsigned count : {1u, 16u, 256u, 1024u}) {
    gfx::TextureGroup group;
    for (unsigned i = 0; i < count; ++i) {
      gfx::PendingUpload u;
      u.texture = i + 1;
      u.job = job;
      group.enqueue(std::move(u));
    }
    const unsigned draws = 262144 / count;
    for (unsigned period : {draws, 64u, 1u}) {
      for (int sample = -1; sample < 7; ++sample) {
        std::uint64_t probes = 0, unexpected = 0;
        std::uint64_t begin{}, end{};
        const bool timed = platform::profile_cpu_time(host, begin);
        const auto start = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < draws; ++i) {
          if (!(i & (period - 1))) completions.fetch_add(1, std::memory_order_release);
          group.drain_ready(completions.load(std::memory_order_acquire), [&](const gfx::PendingUpload&) {
            ++probes;
            return done.load(std::memory_order_acquire);
          }, [&](auto&) { ++unexpected; return false; });
        }
        const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
        const auto cpu = timed && platform::profile_cpu_time(host, end) && end >= begin ?
            static_cast<double>(end - begin) / draws : -1.0;
        REQUIRE(unexpected == 0);
        REQUIRE(probes == std::uint64_t(count) * (draws / period));
        REQUIRE(group.pending_count.load() == count);
        if (sample >= 0)
          std::printf("ASTCPOLL %u %u %d %u %llu %.3f %.3f\n", count, period, sample, draws,
                      static_cast<unsigned long long>(probes), elapsed.count() / draws, cpu);
      }
    }
  }
}
TEST_CASE("gfx ASTC jobs account for full blocks even at the end of a mip chain") {
  const auto block = constant_block(37, 83, 171, 209);
  for (unsigned w : {1u, 5u}) {
    for (bool bc7 : {true, false}) {
      // One ASTC 6x6 block produces either one or four BC7 blocks.
      auto job = gfx::start_astc_job(0x93B4, w, w, 1, {block.begin(), block.end()}, {}, bc7);
      const auto expected = bc7 ? gfx::transcode_astc_bc7(0x93B4, w, w, 1, block)
                                : gfx::decode_astc(0x93B4, w, w, 1, block);
      const auto bytes = std::max(block.size(), expected.size());
      CHECK(gfx::astc_job_bytes(*job) == bytes);
      CHECK(gfx::finish_astc_job(*job) == expected);
      CHECK(gfx::astc_job_done(*job));
      CHECK(gfx::astc_job_bytes(*job) == bytes);
    }
  }
}
TEST_CASE("gfx ASTC cache keeps job results alive and mutable reads independent") {
  const auto cache = std::filesystem::temp_directory_path() /
      ("Venture-gfx-jobs-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto file = cache / "textures.vtx";
  const auto block = constant_block(37, 83, 171, 209);
  for (bool bc7 : {false, true}) {
    constexpr unsigned w = 257, h = 129, f = 0x93B0;
    std::vector<std::uint8_t> blocks(gfx::astc_size(f, w, h, 1));
    for (std::size_t i = 0; i < blocks.size(); i += block.size())
      std::copy(block.begin(), block.end(), blocks.data() + i);
    auto decode = [&](const std::filesystem::path& directory) {
      return bc7 ? gfx::transcode_astc_bc7(f, w, h, 1, blocks, directory)
                 : gfx::decode_astc(f, w, h, 1, blocks, directory);
    };
    const auto expected = decode({});
    auto start = [&] { return gfx::start_astc_job(f, w, h, 1, blocks, cache, bc7); };
    const auto prior = std::filesystem::exists(file) ? std::filesystem::file_size(file) : 4;
    auto first = start(), second = start(), third = start();
    CHECK(gfx::finish_astc_job(*first) == expected);
    first.reset();
    auto copy = decode(cache);
    REQUIRE(copy == expected);
    std::fill(copy.begin(), copy.end(), 0);
    CHECK(gfx::finish_astc_job(*second) == expected);
    CHECK(gfx::finish_astc_job(*third) == expected);
    third.reset();
    gfx::flush_texture_caches();
    const auto size = std::filesystem::file_size(file);
    // Concurrent completions must publish just one record.
    CHECK(size > prior + expected.size());
    CHECK(size < prior + 2 * expected.size());
    CHECK(gfx::finish_astc_job(*second) == expected);
    CHECK(decode(cache) == expected);
    gfx::flush_texture_caches();
    CHECK(std::filesystem::file_size(file) == size);
  }
  std::error_code ignored;
  std::filesystem::remove_all(cache, ignored);
}
TEST_CASE("gfx ASTC cache shares uploads only while a caller holds them") {
  const auto cache = std::filesystem::temp_directory_path() /
      ("Venture-gfx-live-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto block = constant_block(120, 60, 170, 210);
  auto upload = [&] { return gfx::prepare_astc_upload(0x93B0, 4, 4, 1, block, cache, false); };
  auto first = upload();
  gfx::flush_texture_caches();
  std::weak_ptr<const std::vector<std::uint8_t>> lifetime = first;
  const auto other = constant_block(78, 42, 19, 255);
  auto neighbor = gfx::prepare_astc_upload(0x93B0, 4, 4, 1, other, cache, false);
  gfx::flush_texture_caches();
  CHECK((*neighbor)[0] == 78);
  auto second = upload();
  CHECK(first == second);
  auto copy = gfx::decode_astc(0x93B0, 4, 4, 1, block, cache);
  REQUIRE(copy == *first);
  copy[0] = 0;
  first.reset();
  CHECK((*second)[0] == 120);
  second.reset();
  CHECK(lifetime.expired());
  auto from_disk = upload();
  CHECK((*from_disk)[0] == 120);
  CHECK(upload() == from_disk);
  CHECK(gfx::prepare_astc_upload(0x93B0, 4, 4, 1, other, cache, false) == neighbor);
  gfx::flush_texture_caches();
  std::error_code ignored;
  std::filesystem::remove_all(cache, ignored);
}
TEST_CASE("gfx ASTC cache validates every chunk and recovers after a short read") {
  const auto cache = std::filesystem::temp_directory_path() /
      ("Venture-gfx-chunks-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto file = cache / "textures.vtx";
  // Two complete 256 KiB chunks, a partial chunk and a non-word tail.
  constexpr unsigned w = 513, h = 257, format = 0x93B0;
  const auto block = constant_block(31, 61, 97, 151);
  std::vector<std::uint8_t> blocks(gfx::astc_size(format, w, h, 1));
  for (std::size_t i = 0; i < blocks.size(); i += block.size())
    std::copy(block.begin(), block.end(), blocks.data() + i);
  const auto expected = gfx::decode_astc(format, w, h, 1, blocks);
  auto upload = [&] { return gfx::prepare_astc_upload(format, w, h, 1, blocks, cache, false); };
  CHECK(*upload() == expected);
  gfx::flush_texture_caches();
  auto size = std::filesystem::file_size(file);
  CHECK(gfx::decode_astc(format, w, h, 1, blocks, cache) == expected);
  gfx::flush_texture_caches();
  CHECK(std::filesystem::file_size(file) == size);
  for (auto index : {0u, 256u * 1024, w * h * 4 - 1}) {
    CAPTURE(index);
    {
      std::fstream edit(file, std::ios::binary | std::ios::in | std::ios::out);
      edit.seekp(static_cast<std::streamoff>(size - expected.size() + index));
      edit.put(0);
      REQUIRE(edit.good());
    }
    CHECK(*upload() == expected);
    gfx::flush_texture_caches();
    REQUIRE(std::filesystem::file_size(file) > size);
    size = std::filesystem::file_size(file);
  }
  // The lookup succeeds through the first chunk, then the second read
  // ends early. The decoder must still receive room for the entire mip.
  std::filesystem::resize_file(file, size - expected.size() + 256 * 1024 + 17);
  CHECK(gfx::decode_astc(format, w, h, 1, blocks, cache) == expected);
  gfx::flush_texture_caches();
  std::error_code ignored;
  std::filesystem::remove_all(cache, ignored);
}
TEST_CASE("gfx ASTC cache checks keys again after opening the pack") {
  const auto cache = std::filesystem::temp_directory_path() /
      ("Venture-gfx-keys-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto file = cache / "textures.vtx";
  const auto block = constant_block(12, 40, 170, 210);
  const auto expected = gfx::decode_astc(0x93B0, 4, 4, 1, block, cache);
  gfx::flush_texture_caches();
  const auto size = std::filesystem::file_size(file);
  {
    // Last byte of the stored key, leaving both header and data unchanged.
    std::fstream edit(file, std::ios::binary | std::ios::in | std::ios::out);
    edit.seekp(static_cast<std::streamoff>(size - expected.size() - 1));
    edit.put('!');
    REQUIRE(edit.good());
  }
  CHECK(gfx::decode_astc(0x93B0, 4, 4, 1, block, cache) == expected);
  gfx::flush_texture_caches();
  CHECK(std::filesystem::file_size(file) > size);
  std::error_code ignored;
  std::filesystem::remove_all(cache, ignored);
}
TEST_CASE("gfx ASTC fallback HLE uploads subuploads storage array and PBO") {
  if (!have_angle()) return;
  EglSession egl;
  GLuint texture{}, fbo{};
  call("glGenTextures", 1, &texture);
  call("glBindTexture", GL_TEXTURE_2D, texture);
  auto red = constant_block(255, 0, 0);
  call("glCompressedTexImage2D", GL_TEXTURE_2D, 0, 0x93B0, 4, 4, 0, 16,
       red.data());
  CHECK(call("glGetError") == GL_NO_ERROR);
  GLint format{}, compressed{};
  call("glGetTexLevelParameteriv", GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT,
       &format);
  call("glGetTexLevelParameteriv", GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED,
       &compressed);
  CHECK(format == 0x93B0);
  CHECK(compressed == GL_TRUE);
  // The guest reports the compressed format, but ANGLE must retain main's
  // eight-bit LDR backing rather than the held HDR fallback's FP16 storage.
  if (gfx::current_gl_state()->astc_fallback) {
    GLint native_format{};
    gfx::angle_function<PFNGLGETTEXLEVELPARAMETERIVPROC, "glGetTexLevelParameteriv">()(
        GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &native_format);
    const std::string storage = gfx::current_gl_state()->bc7_fallback ? "BC7" : "RGBA8";
    MESSAGE("ASTC fallback storage: " << storage);
    CHECK(native_format == (gfx::current_gl_state()->bc7_fallback
                                ? GL_COMPRESSED_RGBA_BPTC_UNORM_EXT
                                : GL_RGBA8));
  }
  // BC7 mode 6 endpoints share one p-bit across channels: opaque red is 255,1,1.
  auto near = [](std::array<std::uint8_t, 4> a, std::array<std::uint8_t, 4> b) {
    for (int c = 0; c < 4; ++c)
      if (std::abs(int(a[c]) - int(b[c])) > (c == 3 ? 0 : 1)) return false;
    return true;
  };
  auto p = sample_texture(texture);
  CHECK(near(p, {255, 0, 0, 255}));
  call("glGenFramebuffers", 1, &fbo);
  call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
  call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
       GL_TEXTURE_2D, texture, 0);
  CHECK(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) ==
        GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT);
  call("glClear", GL_COLOR_BUFFER_BIT);
  CHECK(call("glGetError") == GL_INVALID_FRAMEBUFFER_OPERATION);
  // The admitted draw must observe storage changes made through a shared
  // context, including cached ineligible -> eligible -> ineligible transitions.
  const EGLint shared_attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  auto shared = g2h(call("eglCreateContext", egl.display, egl.config, egl.context,
                        shared_attributes));
  REQUIRE(shared);
  REQUIRE(call("eglMakeCurrent", egl.display, egl.surface, egl.surface, shared) == EGL_TRUE);
  call("glBindTexture", GL_TEXTURE_2D, texture);
  call("glTexImage2D", GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA,
       GL_UNSIGNED_BYTE, 0);
  CHECK(call("glGetError") == GL_NO_ERROR);
  REQUIRE(call("eglMakeCurrent", egl.display, egl.surface, egl.surface, egl.context) == EGL_TRUE);
  call("glClear", GL_COLOR_BUFFER_BIT);
  CHECK(call("glGetError") == GL_NO_ERROR);
  REQUIRE(call("eglMakeCurrent", egl.display, egl.surface, egl.surface, shared) == EGL_TRUE);
  call("glCompressedTexImage2D", GL_TEXTURE_2D, 0, 0x93B0, 4, 4, 0, 16, red.data());
  CHECK(call("glGetError") == GL_NO_ERROR);
  REQUIRE(call("eglMakeCurrent", egl.display, egl.surface, egl.surface, egl.context) == EGL_TRUE);
  call("glClear", GL_COLOR_BUFFER_BIT);
  CHECK(call("glGetError") == GL_INVALID_FRAMEBUFFER_OPERATION);
  CHECK(call("eglDestroyContext", egl.display, shared) == EGL_TRUE);
  call("glDeleteFramebuffers", 1, &fbo);
  fbo = 0;
  auto green = constant_block(0, 255, 0);
  call("glCompressedTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, 4, 4, 0x93B0, 16,
       green.data());
  p = sample_texture(texture);
  CHECK(near(p, {0, 255, 0, 255}));
  call("glCompressedTexSubImage2D", GL_TEXTURE_2D, 0, 1, 0, 3, 4, 0x93B0, 16,
       green.data());
  CHECK(call("glGetError") == GL_INVALID_OPERATION);
  call("glDeleteTextures", 1, &texture);
  call("glDeleteFramebuffers", 1, &fbo);
  call("glGenTextures", 1, &texture);
  call("glBindTexture", GL_TEXTURE_2D_ARRAY, texture);
  call("glTexStorage3D", GL_TEXTURE_2D_ARRAY, 1, 0x93D0, 4, 4, 2);
  GLuint buffer{};
  call("glGenBuffers", 1, &buffer);
  call("glBindBuffer", GL_PIXEL_UNPACK_BUFFER, buffer);
  call("glBufferData", GL_PIXEL_UNPACK_BUFFER, 16, red.data(), GL_STATIC_DRAW);
  call("glCompressedTexSubImage3D", GL_TEXTURE_2D_ARRAY, 0, 0, 0, 1, 4, 4, 1,
       0x93D0, 16, 0);
  CHECK(call("glGetError") == GL_NO_ERROR);
  call("glBindBuffer", GL_PIXEL_UNPACK_BUFFER, 0);
  call("glGetTexLevelParameteriv", GL_TEXTURE_2D_ARRAY, 0,
       GL_TEXTURE_INTERNAL_FORMAT, &format);
  CHECK(format == 0x93D0);
  call("glDeleteBuffers", 1, &buffer);
  call("glDeleteTextures", 1, &texture);
  // 6x6 footprints: a region at texel 6 is off the 4x4 grid BC7 storage uses.
  call("glGenTextures", 1, &texture);
  call("glBindTexture", GL_TEXTURE_2D, texture);
  call("glTexStorage2D", GL_TEXTURE_2D, 1, 0x93B4, 12, 12);
  for (GLint y : {0, 6})
    for (GLint x : {0, 6})
      call("glCompressedTexSubImage2D", GL_TEXTURE_2D, 0, x, y, 6, 6, 0x93B4, 16,
           (x || y ? green : red).data());
  CHECK(call("glGetError") == GL_NO_ERROR);
  call("glDeleteTextures", 1, &texture);
}
TEST_CASE("gfx ASTC fallback uploads decoded in the background reach every later use") {
  if (!have_angle()) return;
  EglSession egl;
  if (!gfx::current_gl_state()->astc_fallback) {
    MESSAGE("Native ASTC support bypasses deferred uploads");
    return;
  }
  const auto red = constant_block(255, 0, 0), green = constant_block(0, 255, 0), blue = constant_block(0, 0, 255);
  auto near = [](std::array<std::uint8_t, 4> a, std::array<std::uint8_t, 4> b) {
    for (int c = 0; c < 4; ++c)
      if (std::abs(int(a[c]) - int(b[c])) > (c == 3 ? 0 : 1)) return false;
    return true;
  };
  auto& group = *gfx::current_gl_state()->textures;
  // Uploads wait for a draw and apply in call order.
  GLuint a{};
  call("glGenTextures", 1, &a);
  call("glBindTexture", GL_TEXTURE_2D, a);
  call("glTexStorage2D", GL_TEXTURE_2D, 1, 0x93B0, 4, 4);
  call("glCompressedTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, 4, 4, 0x93B0, 16, red.data());
  call("glCompressedTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, 4, 4, 0x93B0, 16, green.data());
  CHECK(call("glGetError") == GL_NO_ERROR);
  CHECK(group.pending_count.load() == 2);
  CHECK(near(sample_texture(a), {0, 255, 0, 255}));
  CHECK(group.pending_count.load() == 0);
  // An upload made in a shared context is applied before this context samples it.
  const EGLint shared_attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  auto shared = g2h(call("eglCreateContext", egl.display, egl.config, egl.context, shared_attributes));
  REQUIRE(shared);
  REQUIRE(call("eglMakeCurrent", egl.display, egl.surface, egl.surface, shared) == EGL_TRUE);
  call("glBindTexture", GL_TEXTURE_2D, a);
  call("glCompressedTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, 4, 4, 0x93B0, 16, blue.data());
  REQUIRE(call("eglMakeCurrent", egl.display, egl.surface, egl.surface, egl.context) == EGL_TRUE);
  CHECK(near(sample_texture(a), {0, 0, 255, 255}));
  CHECK(call("eglDestroyContext", egl.display, shared) == EGL_TRUE);
  // A deleted texture's pending upload never reaches a texture reusing its name.
  GLuint b{};
  call("glGenTextures", 1, &b);
  call("glBindTexture", GL_TEXTURE_2D, b);
  call("glTexStorage2D", GL_TEXTURE_2D, 1, 0x93B0, 4, 4);
  call("glCompressedTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, 4, 4, 0x93B0, 16, red.data());
  call("glDeleteTextures", 1, &b);
  CHECK(group.pending_count.load() == 0);
  call("glGenTextures", 1, &b);
  call("glBindTexture", GL_TEXTURE_2D, b);
  call("glTexStorage2D", GL_TEXTURE_2D, 1, 0x93B0, 4, 4);
  call("glCompressedTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, 4, 4, 0x93B0, 16, green.data());
  CHECK(near(sample_texture(b), {0, 255, 0, 255}));
  call("glDeleteTextures", 1, &b);
  // A new image of the level replaces the contents of earlier pending uploads.
  GLuint c{};
  call("glGenTextures", 1, &c);
  call("glBindTexture", GL_TEXTURE_2D, c);
  call("glCompressedTexImage2D", GL_TEXTURE_2D, 0, 0x93B0, 4, 4, 0, 16, red.data());
  call("glCompressedTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, 4, 4, 0x93B0, 16, green.data());
  call("glCompressedTexImage2D", GL_TEXTURE_2D, 0, 0x93B0, 4, 4, 0, 16, blue.data());
  CHECK(call("glGetError") == GL_NO_ERROR);
  CHECK(near(sample_texture(c), {0, 0, 255, 255}));
  // Simulate a completed sweep while an unrelated decode is still running.
  // Exercise JIT admission before and after binding the pending texture.
  call("glBindTexture", GL_TEXTURE_2D, a);
  call("glCompressedTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, 4, 4, 0x93B0, 16, green.data());
  call("glBindTexture", GL_TEXTURE_2D, c);
  auto state = gfx::current_gl_state();
  std::uint64_t swept;
  {
    std::lock_guard lock(group.lock);
    REQUIRE(group.pending.size() == 1);
    REQUIRE_FALSE(gfx::finish_astc_job(*group.pending.front().job).empty());
    swept = gfx::astc_job_completions();
    group.drain_ready(swept, [](const auto&) { return false; }, [](auto&) { return false; });
    CHECK(state->pending_bindings().empty());
    CHECK(state->uploads_idle(true, swept));
  }
  auto& thread = GuestThread::adopt_current();
  const auto* info = test::graphics_function("glDrawArrays");
  REQUIRE(info);
  REQUIRE(info->try_handler);
  test::FakeCpu cpu;
  cpu.set_x(0, GL_TRIANGLES);
  cpu.set_x(2, 3);
  hle::CallContext ctx(thread, cpu, *info);
  REQUIRE(info->try_handler(ctx));
  call("glGetError");  // No program is bound.
  if (gfx::astc_job_completions() == swept) CHECK(group.pending_count.load() == 1);
  call("glBindTexture", GL_TEXTURE_2D, a);
  cpu.set_x(0, GL_TRIANGLES);
  REQUIRE(info->try_handler(ctx));
  call("glGetError");
  CHECK(group.pending_count.load() == 0);
  CHECK(near(sample_texture(a), {0, 255, 0, 255}));
  // A texture bound on another unit is applied before a draw too.
  call("glBindTexture", GL_TEXTURE_2D, a);
  call("glCompressedTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, 4, 4, 0x93B0, 16, red.data());
  call("glActiveTexture", GL_TEXTURE1);
  call("glBindTexture", GL_TEXTURE_2D, a);
  call("glActiveTexture", GL_TEXTURE0);
  call("glBindTexture", GL_TEXTURE_2D, c);
  call("glDrawArrays", GL_TRIANGLES, 0, 3);  // no program: an error, after the uploads
  call("glGetError");
  CHECK(group.pending_count.load() == 0);
  call("glDeleteTextures", 1, &a);
  call("glDeleteTextures", 1, &c);
}
TEST_CASE("gfx ANGLE ETC2 EAC fallback sampled readback") {
  if (!have_angle()) return;
  EglSession egl;
  // ETC2 individual RGB mode: zero base, modifier +2 in every texel. EAC
  // unsigned maximum block saturates every R11 component to 1.0.
  for (GLenum format : {GL_COMPRESSED_RGB8_ETC2, GL_COMPRESSED_R11_EAC,
                        GL_COMPRESSED_RG11_EAC}) {
    std::array<std::uint8_t, 16> blocks{};
    if (format != GL_COMPRESSED_RGB8_ETC2) blocks.fill(255);
    GLuint texture{};
    call("glGenTextures", 1, &texture);
    call("glBindTexture", GL_TEXTURE_2D, texture);
    call("glCompressedTexImage2D", GL_TEXTURE_2D, 0, format, 4, 4, 0,
         format == GL_COMPRESSED_RG11_EAC ? 16 : 8, blocks.data());
    CHECK(call("glGetError") == GL_NO_ERROR);
    auto pixel = sample_texture(texture);
    CHECK(pixel[0] == (format == GL_COMPRESSED_RGB8_ETC2 ? 2 : 255));
    CHECK(pixel[1] == (format == GL_COMPRESSED_RGB8_ETC2  ? 2
                       : format == GL_COMPRESSED_RG11_EAC ? 255
                                                          : 0));
    CHECK(pixel[2] == (format == GL_COMPRESSED_RGB8_ETC2 ? 2 : 0));
    CHECK(pixel[3] == 255);
    call("glDeleteTextures", 1, &texture);
  }
}

namespace {
template <class T>
T vkfn(const char* name) {
  auto& gpu = gfx::gpu_device();
  return reinterpret_cast<T>(gpu.get_instance_proc_addr(gpu.instance, name));
}
std::uint32_t memory_type(std::uint32_t mask, VkMemoryPropertyFlags flags) {
  VkPhysicalDeviceMemoryProperties properties{};
  vkfn<PFN_vkGetPhysicalDeviceMemoryProperties>(
      "vkGetPhysicalDeviceMemoryProperties")(gfx::gpu_device().physical_device,
                                             &properties);
  for (std::uint32_t i = 0; i < properties.memoryTypeCount; ++i)
    if ((mask & (1u << i)) &&
        (properties.memoryTypes[i].propertyFlags & flags) == flags)
      return i;
  FAIL("No compatible Vulkan memory type");
  return 0;
}
struct CopyTarget {
  VkImage image{};
  VkDeviceMemory image_memory{}, buffer_memory{};
  VkBuffer buffer{};
  VkCommandPool pool{};
  VkCommandBuffer command{};
  VkFence fence{};
  std::uint32_t layers, width, height, levels;
  VkDeviceSize bytes = 0;
  explicit CopyTarget(std::uint32_t layer_count, std::uint32_t w = 4, std::uint32_t h = 4,
                      std::uint32_t mips = 1, VkFormat format = VK_FORMAT_R8G8B8A8_UNORM)
      : layers(layer_count), width(w), height(h), levels(mips) {
    for (std::uint32_t level = 0; level < levels; ++level)
      bytes += VkDeviceSize(std::max(1u, width >> level)) * std::max(1u, height >> level) * 4 * layers;
    auto d = gfx::gpu_device().device;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {width, height, 1};
    info.mipLevels = levels;
    info.arrayLayers = layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                 VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    REQUIRE(vkfn<PFN_vkCreateImage>("vkCreateImage")(d, &info, nullptr,
                                                     &image) == VK_SUCCESS);
    VkMemoryRequirements req{};
    vkfn<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(
        d, image, &req);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memory_type(req.memoryTypeBits, 0);
    REQUIRE(vkfn<PFN_vkAllocateMemory>("vkAllocateMemory")(
                d, &alloc, nullptr, &image_memory) == VK_SUCCESS);
    REQUIRE(vkfn<PFN_vkBindImageMemory>("vkBindImageMemory")(
                d, image, image_memory, 0) == VK_SUCCESS);
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bc.size = bytes;
    bc.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    REQUIRE(vkfn<PFN_vkCreateBuffer>("vkCreateBuffer")(d, &bc, nullptr,
                                                       &buffer) == VK_SUCCESS);
    vkfn<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(
        d, buffer, &req);
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = memory_type(
        req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    REQUIRE(vkfn<PFN_vkAllocateMemory>("vkAllocateMemory")(
                d, &alloc, nullptr, &buffer_memory) == VK_SUCCESS);
    REQUIRE(vkfn<PFN_vkBindBufferMemory>("vkBindBufferMemory")(
                d, buffer, buffer_memory, 0) == VK_SUCCESS);
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pc.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pc.queueFamilyIndex = gfx::gpu_device().queue_family;
    REQUIRE(vkfn<PFN_vkCreateCommandPool>("vkCreateCommandPool")(
                d, &pc, nullptr, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo cb{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cb.commandPool = pool;
    cb.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cb.commandBufferCount = 1;
    REQUIRE(vkfn<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(
                d, &cb, &command) == VK_SUCCESS);
    VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    REQUIRE(vkfn<PFN_vkCreateFence>("vkCreateFence")(d, &fc, nullptr, &fence) ==
            VK_SUCCESS);
  }
  // Reads `source` (by default the target image) from `layout`, restoring it.
  std::vector<std::uint8_t> read(std::uint64_t* before_read_ns = nullptr, VkImage source = VK_NULL_HANDLE,
                                 VkImageLayout layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
    if (!source) source = image;
    auto& gpu = gfx::gpu_device();
    VkQueryPool query{};
    if (before_read_ns) {
      VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
      info.queryType = VK_QUERY_TYPE_TIMESTAMP;
      info.queryCount = 1;
      REQUIRE(vkfn<PFN_vkCreateQueryPool>("vkCreateQueryPool")(
          gpu.device, &info, nullptr, &query) == VK_SUCCESS);
    }
    vkfn<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(command, 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    REQUIRE(vkfn<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(
                command, &begin) == VK_SUCCESS);
    if (query) {
      vkfn<PFN_vkCmdResetQueryPool>("vkCmdResetQueryPool")(command, query, 0, 1);
      vkfn<PFN_vkCmdWriteTimestamp>("vkCmdWriteTimestamp")(
          command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, query, 0);
    }
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b.oldLayout = layout;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = source;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers};
    auto barrier = vkfn<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    barrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    std::vector<VkBufferImageCopy> copies(levels);
    VkDeviceSize offset = 0;
    for (std::uint32_t level = 0; level < levels; ++level) {
      auto& copy = copies[level];
      copy.bufferOffset = offset;
      copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, layers};
      copy.imageExtent = {std::max(1u, width >> level), std::max(1u, height >> level), 1};
      offset += VkDeviceSize(copy.imageExtent.width) * copy.imageExtent.height * 4 * layers;
    }
    vkfn<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(
        command, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, levels, copies.data());
    b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    std::swap(b.oldLayout, b.newLayout);
    barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1,
            &b);
    REQUIRE(vkfn<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(command) ==
            VK_SUCCESS);
    vkfn<PFN_vkResetFences>("vkResetFences")(gpu.device, 1, &fence);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    {
      std::lock_guard lock(gpu.queue_lock);
      REQUIRE(gfx::lock_angle_queue());
      auto r = vkfn<PFN_vkQueueSubmit>("vkQueueSubmit")(gpu.queue, 1, &submit,
                                                        fence);
      gfx::unlock_angle_queue();
      REQUIRE(r == VK_SUCCESS);
    }
    REQUIRE(vkfn<PFN_vkWaitForFences>("vkWaitForFences")(
                gpu.device, 1, &fence, VK_TRUE, 10000000000) == VK_SUCCESS);
    if (query) {
      std::uint64_t ticks{};
      REQUIRE(vkfn<PFN_vkGetQueryPoolResults>("vkGetQueryPoolResults")(
          gpu.device, query, 0, 1, sizeof(ticks), &ticks, sizeof(ticks),
          VK_QUERY_RESULT_64_BIT) == VK_SUCCESS);
      VkPhysicalDeviceProperties properties{};
      vkfn<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(
          gpu.physical_device, &properties);
      *before_read_ns = std::uint64_t(double(ticks) * properties.limits.timestampPeriod);
      vkfn<PFN_vkDestroyQueryPool>("vkDestroyQueryPool")(gpu.device, query, nullptr);
    }
    void* data{};
    REQUIRE(vkfn<PFN_vkMapMemory>("vkMapMemory")(gpu.device, buffer_memory, 0,
                                                 bytes, 0,
                                                 &data) == VK_SUCCESS);
    auto* p = static_cast<std::uint8_t*>(data);
    std::vector<std::uint8_t> result(p, p + bytes);
    vkfn<PFN_vkUnmapMemory>("vkUnmapMemory")(gpu.device, buffer_memory);
    return result;
  }
  ~CopyTarget() {
    auto d = gfx::gpu_device().device;
    vkfn<PFN_vkDestroyFence>("vkDestroyFence")(d, fence, nullptr);
    vkfn<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(d, pool, nullptr);
    vkfn<PFN_vkDestroyBuffer>("vkDestroyBuffer")(d, buffer, nullptr);
    vkfn<PFN_vkDestroyImage>("vkDestroyImage")(d, image, nullptr);
    vkfn<PFN_vkFreeMemory>("vkFreeMemory")(d, buffer_memory, nullptr);
    vkfn<PFN_vkFreeMemory>("vkFreeMemory")(d, image_memory, nullptr);
  }
};
}  // namespace
TEST_CASE(
    "gfx XR bridge copies and reacquires real Vulkan images including stereo "
    "arrays") {
  if (!have_angle()) return;
  EglSession egl;
  for (std::uint32_t layers : {1u, 2u}) {
    CopyTarget target(layers);
    gfx::XrImageDescription description;
    description.width = 4;
    description.height = 4;
    description.layers = layers;
    description.images = {&target.image, 1};
    std::string error;
    auto bridge = gfx::XrImageBridge::create(description, &error);
    INFO(error);
    REQUIRE(bridge);
    CHECK_FALSE(bridge->release(0, &error));
    GLuint external{};
    if (layers > 1) {
      call("glGenTextures", 1, &external);
      call("glBindTexture", GL_TEXTURE_2D_ARRAY, external);
      call("glTexStorage3D", GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, 4, 4, layers);
    }
    GLuint fbo{};
    GLuint end_query{};
    gfx::angle_function<PFNGLGENQUERIESEXTPROC>("glGenQueriesEXT")(1, &end_query);
    call("glGenFramebuffers", 1, &fbo);
    call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
    for (int frame = 0; frame < 2; ++frame) {
      REQUIRE(bridge->acquire(0, &error));
      const GLuint source = frame == 1 && external ? external : bridge->textures()[0];
      if (layers == 1 && frame == 0)
        CHECK_FALSE(bridge->release(0, &error, true, source));
      for (GLuint layer = 0; layer < layers; ++layer) {
        if (layers == 1)
          call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
               GL_TEXTURE_2D, source, 0);
        else
          call("glFramebufferTextureLayer", GL_FRAMEBUFFER,
               GL_COLOR_ATTACHMENT0, source, 0, layer);
        REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) ==
                GL_FRAMEBUFFER_COMPLETE);
        call("glClearColor", layer == 0 ? 1.0f : 0.0f, layer == 1 ? 1.0f : 0.0f,
             static_cast<float>(frame), 1.0f);
        call("glClear", GL_COLOR_BUFFER_BIT);
        // Distinct GL top row verifies the Vulkan output orientation, not just color.
        call("glEnable", GL_SCISSOR_TEST);
        call("glScissor", 0, 3, 4, 1);
        call("glClearColor", 0.0f, 0.0f, 1.0f, 1.0f);
        call("glClear", GL_COLOR_BUFFER_BIT);
        call("glDisable", GL_SCISSOR_TEST);
      }
      REQUIRE(bridge->release(0, &error, true, source == external ? external : 0, end_query));
      std::uint64_t before_read_ns{};
      auto bytes = target.read(&before_read_ns);
      // The host's fence has completed, but no subsequent GL frame or flush
      // has submitted a deferred timestamp on our behalf.
      GLuint ready{};
      gfx::angle_function<PFNGLGETQUERYOBJECTUIVEXTPROC>("glGetQueryObjectuivEXT")(
          end_query, GL_QUERY_RESULT_AVAILABLE_EXT, &ready);
      CHECK(ready == GL_TRUE);
      GLuint64 end_ns{};
      gfx::angle_function<PFNGLGETQUERYOBJECTUI64VEXTPROC>("glGetQueryObjectui64vEXT")(
          end_query, GL_QUERY_RESULT_EXT, &end_ns);
      CHECK(end_ns <= before_read_ns);
      for (std::uint32_t layer = 0; layer < layers; ++layer)
        for (std::size_t p = 64 * layer; p < 64 * (layer + 1); p += 4) {
          const bool top = p % 64 < 16;
          CHECK(bytes[p] == (!top && layer == 0 ? 255 : 0));
          CHECK(bytes[p + 1] == (!top && layer == 1 ? 255 : 0));
          CHECK(bytes[p + 2] == (top ? 255 : frame * 255));
          CHECK(bytes[p + 3] == 255);
        }
    }
    call("glDeleteFramebuffers", 1, &fbo);
    gfx::angle_function<PFNGLDELETEQUERIESEXTPROC>("glDeleteQueriesEXT")(1, &end_query);
    bridge.reset();
    if (external) call("glDeleteTextures", 1, &external);
  }
}

TEST_CASE("gfx external XR subresources omit aggregate storage and preserve every eye and mip") {
  if (!have_angle()) return;
  EglSession egl;
  for (std::uint32_t levels : {1u, 12u}) {
    CopyTarget target(2, 2800, 2856, levels);
    gfx::XrImageDescription desc;
    desc.width = 2800; desc.height = 2856; desc.layers = 2; desc.mip_count = levels;
    desc.images = {&target.image, 1};
    std::string error;
    auto ordinary = gfx::XrImageBridge::create(desc, &error);
    REQUIRE_MESSAGE(ordinary, error);
    desc.external_subresources = true;
    auto external = gfx::XrImageBridge::create(desc, &error);
    REQUIRE_MESSAGE(external, error);
    const auto before = ordinary->storage_census(), after = external->storage_census();
    CHECK(before.aggregate_textures == 1);
    CHECK(after.aggregate_textures == 0);
    CHECK(before.subresource_textures == 2 * levels);
    CHECK(after.subresource_textures == before.subresource_textures);
    CHECK(after.subresource_bytes == before.subresource_bytes);
    CHECK(before.aggregate_bytes == before.subresource_bytes);
    CHECK(after.aggregate_bytes == 0);
    CHECK(external->textures().empty());
    MESSAGE("PCVR omitted aggregate payload: ", before.aggregate_bytes, " bytes; levels=", levels);
  }
  GLuint source{};
  call("glGenTextures", 1, &source);
  call("glBindTexture", GL_TEXTURE_2D_ARRAY, source);
  call("glTexStorage3D", GL_TEXTURE_2D_ARRAY, 4, GL_RGBA8, 8, 4, 2);
  for (unsigned level = 0; level < 4; ++level) {
    const auto w = std::max(1u, 8u >> level), h = std::max(1u, 4u >> level);
    std::vector<std::uint8_t> pixels(w * h * 2 * 4);
    for (unsigned layer = 0; layer < 2; ++layer)
      for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) {
        const std::array<std::uint8_t, 4> color{std::uint8_t(20 * level),
            std::uint8_t(80 * layer), std::uint8_t(30 * y + x), 255};
        std::copy(color.begin(), color.end(), pixels.begin() + ((layer * h + y) * w + x) * 4);
      }
    call("glTexSubImage3D", GL_TEXTURE_2D_ARRAY, level, 0, 0, 0, w, h, 2,
         GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
  }
  for (bool bottom_up : {false, true}) {
    std::vector<std::uint8_t> expected;
    for (bool external : {false, true}) {
      CopyTarget target(2, 8, 4, 4);
      gfx::XrImageDescription desc;
      desc.width = 8; desc.height = 4; desc.layers = 2; desc.mip_count = 4;
      desc.images = {&target.image, 1}; desc.external_subresources = external;
      std::string error;
      auto bridge = gfx::XrImageBridge::create(desc, &error);
      REQUIRE_MESSAGE(bridge, error);
      REQUIRE(bridge->acquire(0, &error));
      if (external) CHECK_FALSE(bridge->release(0, &error, bottom_up));
      REQUIRE_MESSAGE(bridge->release(0, &error, bottom_up, source), error);
      auto pixels = target.read();
      if (!external) expected = pixels;
      else CHECK(pixels == expected);
    }
  }
  call("glDeleteTextures", 1, &source);
  CHECK(call("glGetError") == GL_NO_ERROR);
}
TEST_CASE("gfx multiview eye layers survive MSAA resolve and XR orientation conversion") {
  if (!have_angle()) return;
  EglSession egl;
  const auto* extensions = g2h<const char>(call("glGetString", GL_EXTENSIONS));
  REQUIRE(gfx::has_extension(extensions, "GL_OVR_multiview"));
  REQUIRE(gfx::has_extension(extensions, "GL_OVR_multiview2"));
  const bool msaa = gfx::has_extension(extensions, "GL_OVR_multiview_multisampled_render_to_texture");
  REQUIRE(gfx::has_extension(extensions, "GL_ANGLE_multiview_multisample"));
  MESSAGE("Multiview MSAA exposed: ", msaa);
  const char* sources[]{
      "#version 300 es\n#extension GL_OVR_multiview2 : require\nlayout(num_views=2) in; flat out uint eye; void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);eye=gl_ViewID_OVR;}",
      "#version 300 es\n#extension GL_OVR_multiview2 : require\nprecision highp float;flat in highp uint eye;out vec4 color;void main(){color=vec4(eye==0u?1.:0.,eye==1u?1.:0.,gl_FragCoord.y>2.?1.:0.,1.);}"};
  GLuint shaders[2];
  auto program = call("glCreateProgram");
  for (int i=0; i<2; ++i) {
    shaders[i] = static_cast<GLuint>(call("glCreateShader", i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER));
    call("glShaderSource", shaders[i], 1, &sources[i], 0); call("glCompileShader", shaders[i]);
    GLint compiled{}; call("glGetShaderiv", shaders[i], GL_COMPILE_STATUS, &compiled); REQUIRE(compiled);
    call("glAttachShader", program, shaders[i]);
  }
  call("glLinkProgram", program);
  GLint linked{}; call("glGetProgramiv", program, GL_LINK_STATUS, &linked); REQUIRE(linked);
  call("glUseProgram", program);
  for (int mode : {0, 1, 2}) {
    if (mode == 1 && !msaa) continue;
    CAPTURE(mode);
    CopyTarget target(2);
    REQUIRE(xr::install_angle_xr_images());
    auto* provider = xr::xr_images();
    xr::ImageDesc description{GL_RGBA8, VK_FORMAT_R8G8B8A8_UNORM, 4, 4, 2, 1, 1, 1};
    GLuint texture{};
    REQUIRE(provider->create_ring(description, {&texture, 1}) == XR_SUCCESS);
    GLuint multisample{};
    if (mode == 2) {
      call("glGenTextures", 1, &multisample);
      call("glBindTexture", GL_TEXTURE_2D_MULTISAMPLE_ARRAY, multisample);
      call("glTexStorage3DMultisampleOES", GL_TEXTURE_2D_MULTISAMPLE_ARRAY, 4,
           GL_RGBA8, 4, 4, 2, GL_TRUE);
      REQUIRE(call("glGetError") == GL_NO_ERROR);
    }
    GLuint fbo{}; call("glGenFramebuffers", 1, &fbo); call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
    if (mode != 1)
      call("glFramebufferTextureMultiviewOVR", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, mode == 2 ? multisample : texture, 0, 0, 2);
    else
      call("glFramebufferTextureMultisampleMultiviewOVR", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture, 0, 4, 0, 2);
    REQUIRE(call("glGetError") == GL_NO_ERROR);
    REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    GLuint depth{};
    if (mode == 1) {
      call("glGenTextures", 1, &depth);
      call("glBindTexture", GL_TEXTURE_2D_ARRAY, depth);
      call("glTexStorage3D", GL_TEXTURE_2D_ARRAY, 1, GL_DEPTH24_STENCIL8, 4, 4, 2);
      call("glFramebufferTextureMultisampleMultiviewOVR", GL_FRAMEBUFFER,
           GL_DEPTH_STENCIL_ATTACHMENT, depth, 0, 4, 0, 2);
      REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
      call("glEnable", GL_DEPTH_TEST);
      call("glClearDepthf", 1.f);
      call("glClear", GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    }
    call("glViewport", 0, 0, 4, 4); call("glClearColor", 0.f, 0.f, 0.f, 1.f);
    call("glClear", GL_COLOR_BUFFER_BIT); call("glDrawArrays", GL_TRIANGLES, 0, 3);
    REQUIRE(call("glGetError") == GL_NO_ERROR);
    if (mode == 2) {
      // OVR_multiview forbids blitting a multiview FBO. Resolve its array
      // layers separately, as required for explicit multisample textures.
      GLuint resolve[2]{};
      call("glGenFramebuffers", 2, resolve);
      for (int layer = 0; layer < 2; ++layer) {
        call("glBindFramebuffer", GL_READ_FRAMEBUFFER, resolve[0]);
        call("glFramebufferTextureLayer", GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, multisample, 0, layer);
        call("glBindFramebuffer", GL_DRAW_FRAMEBUFFER, resolve[1]);
        call("glFramebufferTextureLayer", GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture, 0, layer);
        REQUIRE(call("glCheckFramebufferStatus", GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        REQUIRE(call("glCheckFramebufferStatus", GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        call("glBlitFramebuffer", 0, 0, 4, 4, 0, 0, 4, 4, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        REQUIRE(call("glGetError") == GL_NO_ERROR);
      }
      call("glDeleteFramebuffers", 2, resolve);
    }
    REQUIRE(provider->copy_to_image(texture, target.image, description, 0, true) == XR_SUCCESS);
    auto bytes = target.read();
    for (unsigned layer=0; layer<2; ++layer)
      for (unsigned pixel=0; pixel<16; ++pixel) {
        const auto p = layer*64 + pixel*4;
        CHECK(bytes[p] == (layer == 0 ? 255 : 0));
        CHECK(bytes[p+1] == (layer == 1 ? 255 : 0));
        CHECK(bytes[p+2] == (pixel < 8 ? 255 : 0));
      }
    if (mode == 1) {
      // Sampling/copying resolves the implicit MSAA image. A later partial
      // update must preserve the resolved contents of both views.
      call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
      call("glEnable", GL_SCISSOR_TEST);
      call("glScissor", 0, 0, 1, 4);
      call("glClearColor", 0.f, 0.f, 1.f, 1.f);
      call("glClear", GL_COLOR_BUFFER_BIT);
      call("glDisable", GL_SCISSOR_TEST);
      call("glDisable", GL_DEPTH_TEST);
      REQUIRE(call("glGetError") == GL_NO_ERROR);
      REQUIRE(provider->copy_to_image(texture, target.image, description, 0, true) == XR_SUCCESS);
      bytes = target.read();
      for (unsigned layer = 0; layer < 2; ++layer)
        for (unsigned pixel = 0; pixel < 16; ++pixel) {
          const auto p = layer * 64 + pixel * 4;
          const bool cleared = pixel % 4 == 0;
          CHECK(bytes[p] == (!cleared && layer == 0 ? 255 : 0));
          CHECK(bytes[p+1] == (!cleared && layer == 1 ? 255 : 0));
          CHECK(bytes[p+2] == (cleared || pixel < 8 ? 255 : 0));
        }
    }
    call("glBindFramebuffer", GL_FRAMEBUFFER, 0); call("glDeleteFramebuffers", 1, &fbo);
    if (depth) call("glDeleteTextures", 1, &depth);
    if (multisample) call("glDeleteTextures", 1, &multisample);
    REQUIRE(provider->release_images({&target.image, 1}) == XR_SUCCESS);
    provider->destroy_ring({&texture, 1});
  }
  call("glUseProgram", 0); call("glDeleteProgram", program);
  for (auto shader : shaders) call("glDeleteShader", shader);
}

TEST_CASE("gfx base-vertex draws reach both eyes of a multiview framebuffer, plain and multisampled") {
  // The GL state Homeworld: Vast Reaches draws with: base-vertex draws into
  // multisampled render-to-texture multiview eye layers, with the shader's
  // optional #extension inside an #ifdef. ANGLE's own multiview takes it, so no
  // per-eye replay of the draws is needed.
  if (!have_angle()) return;
  EglSession egl;
  const auto* extensions = g2h<const char>(call("glGetString", GL_EXTENSIONS));
  REQUIRE(gfx::has_extension(extensions, "GL_OVR_multiview2"));
  REQUIRE((gfx::has_extension(extensions, "GL_EXT_draw_elements_base_vertex") ||
           gfx::has_extension(extensions, "GL_OES_draw_elements_base_vertex")));
  const bool msaa = gfx::has_extension(extensions, "GL_OVR_multiview_multisampled_render_to_texture");
  const char* sources[]{
      "#version 300 es\n#extension GL_OVR_multiview2 : require\n"
      "#ifdef UNDEFINED_OPTIONAL_EXTENSION\n#extension GL_EXT_shader_texture_lod : enable\n#endif\n"
      "layout(num_views=2) in;\nflat out highp uint eye;\n"
      "void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);eye=gl_ViewID_OVR;}\n",
      "#version 300 es\nprecision highp float;\nflat in highp uint eye;\nout vec4 color;\n"
      "void main(){color=vec4(eye==0u?1.:0.,eye==1u?1.:0.,0.,1.);}\n"};
  GLuint shaders[2];
  const auto program = static_cast<GLuint>(call("glCreateProgram"));
  for (int i = 0; i < 2; ++i) {
    shaders[i] = static_cast<GLuint>(call("glCreateShader", i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER));
    call("glShaderSource", shaders[i], 1, &sources[i], 0);
    call("glCompileShader", shaders[i]);
    GLint compiled{};
    call("glGetShaderiv", shaders[i], GL_COMPILE_STATUS, &compiled);
    REQUIRE(compiled);
    call("glAttachShader", program, shaders[i]);
  }
  call("glLinkProgram", program);
  GLint linked{};
  call("glGetProgramiv", program, GL_LINK_STATUS, &linked);
  REQUIRE(linked);
  call("glUseProgram", program);
  GLuint texture{}, fbo[2]{}, indices{};
  call("glGenTextures", 1, &texture);
  call("glBindTexture", GL_TEXTURE_2D_ARRAY, texture);
  call("glTexStorage3D", GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, 4, 4, 2);
  call("glGenFramebuffers", 2, fbo);
  call("glGenBuffers", 1, &indices);
  call("glBindBuffer", GL_ELEMENT_ARRAY_BUFFER, indices);
  // Indices 1 to 3 with base vertex -1: gl_VertexID 0, 1 and 2.
  const std::uint16_t values[]{1, 2, 3};
  call("glBufferData", GL_ELEMENT_ARRAY_BUFFER, sizeof(values), values, GL_STATIC_DRAW);
  for (const bool multisampled : {false, true}) {
    if (multisampled && !msaa) continue;
    for (int draw = 0; draw < 4; ++draw) {
      CAPTURE(multisampled);
      CAPTURE(draw);
      call("glBindFramebuffer", GL_FRAMEBUFFER, fbo[0]);
      if (multisampled)
        call("glFramebufferTextureMultisampleMultiviewOVR", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture, 0, 4, 0, 2);
      else
        call("glFramebufferTextureMultiviewOVR", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture, 0, 0, 2);
      REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
      call("glViewport", 0, 0, 4, 4);
      call("glClearColor", 0.f, 0.f, 0.f, 1.f);
      call("glClear", GL_COLOR_BUFFER_BIT);
      if (draw == 0) call("glDrawArrays", GL_TRIANGLES, 0, 3);
      if (draw == 1) call("glDrawElementsBaseVertexEXT", GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0, -1);
      if (draw == 2) call("glDrawRangeElementsBaseVertexEXT", GL_TRIANGLES, 1, 3, 3, GL_UNSIGNED_SHORT, 0, -1);
      if (draw == 3) call("glDrawElementsInstancedBaseVertexEXT", GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0, 1, -1);
      REQUIRE(call("glGetError") == GL_NO_ERROR);
      for (int eye = 0; eye < 2; ++eye) {
        CAPTURE(eye);
        call("glBindFramebuffer", GL_FRAMEBUFFER, fbo[1]);
        call("glFramebufferTextureLayer", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture, 0, eye);
        std::array<std::uint8_t, 4> pixel{};
        call("glReadPixels", 1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
        CHECK(pixel[0] == (eye == 0 ? 255 : 0));
        CHECK(pixel[1] == (eye == 1 ? 255 : 0));
        CHECK(pixel[3] == 255);
      }
    }
  }
  call("glBindFramebuffer", GL_FRAMEBUFFER, 0);
  call("glDeleteBuffers", 1, &indices);
  call("glDeleteFramebuffers", 2, fbo);
  call("glDeleteTextures", 1, &texture);
  call("glUseProgram", 0);
  call("glDeleteProgram", program);
  for (auto shader : shaders) call("glDeleteShader", shader);
  CHECK(call("glGetError") == GL_NO_ERROR);
}

TEST_CASE("gfx multisampled render-to-texture depth survives a render pass break") {
  // Unity on Quest attaches its eye depth as a multisampled render-to-texture
  // depth texture (multiview: a depth array) and draws the skybox and the
  // transparent queue after other framebuffers have interrupted the eye pass.
  // A Quest keeps that depth, as ANGLE does through
  // VK_EXT_multisampled_render_to_single_sampled; the emulated path must too.
  if (!have_angle()) return;
  EglSession egl;
  const auto* extensions = g2h<const char>(call("glGetString", GL_EXTENSIONS));
  const bool multiview_msaa = gfx::has_extension(extensions, "GL_OVR_multiview_multisampled_render_to_texture");
  REQUIRE(gfx::has_extension(extensions, "GL_EXT_multisampled_render_to_texture2"));
  constexpr GLsizei size = 64;
  for (const bool multiview : {false, true}) {
    if (multiview && !multiview_msaa) continue;
    CAPTURE(multiview);
    const char* vertex = multiview
        ? "#version 300 es\n#extension GL_OVR_multiview2 : require\nlayout(num_views=2) in; uniform float z;"
          "void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,z,1);}"
        : "#version 300 es\nuniform float z;"
          "void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,z,1);}";
    const char* sources[]{vertex,
        "#version 300 es\nprecision highp float;uniform vec4 c;out vec4 color;void main(){color=c;}"};
    GLuint shaders[2];
    const auto program = static_cast<GLuint>(call("glCreateProgram"));
    for (int i = 0; i < 2; ++i) {
      shaders[i] = static_cast<GLuint>(call("glCreateShader", i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER));
      call("glShaderSource", shaders[i], 1, &sources[i], 0);
      call("glCompileShader", shaders[i]);
      GLint compiled{};
      call("glGetShaderiv", shaders[i], GL_COMPILE_STATUS, &compiled);
      REQUIRE(compiled);
      call("glAttachShader", program, shaders[i]);
    }
    call("glLinkProgram", program);
    GLint linked{};
    call("glGetProgramiv", program, GL_LINK_STATUS, &linked);
    REQUIRE(linked);
    const GLint layers = multiview ? 2 : 1;
    const GLenum target = multiview ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
    GLuint textures[2]{}, fbos[2]{};
    call("glGenTextures", 2, textures);
    call("glGenFramebuffers", 2, fbos);
    for (int i = 0; i < 2; ++i) {
      call("glBindTexture", target, textures[i]);
      const GLenum format = i ? GL_DEPTH24_STENCIL8 : GL_RGBA8;
      if (multiview) call("glTexStorage3D", target, 1, format, size, size, layers);
      else call("glTexStorage2D", target, 1, format, size, size);
    }
    call("glBindFramebuffer", GL_FRAMEBUFFER, fbos[0]);
    for (int i = 0; i < 2; ++i) {
      const GLenum attachment = i ? GL_DEPTH_STENCIL_ATTACHMENT : GL_COLOR_ATTACHMENT0;
      if (multiview)
        call("glFramebufferTextureMultisampleMultiviewOVR", GL_FRAMEBUFFER, attachment, textures[i], 0, 4, 0, 2);
      else
        call("glFramebufferTexture2DMultisampleEXT", GL_FRAMEBUFFER, attachment, GL_TEXTURE_2D, textures[i], 0, 4);
    }
    REQUIRE(call("glGetError") == GL_NO_ERROR);
    REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    call("glUseProgram", program);
    const auto z = static_cast<GLint>(call("glGetUniformLocation", program, "z"));
    const auto c = static_cast<GLint>(call("glGetUniformLocation", program, "c"));
    call("glViewport", 0, 0, size, size);
    call("glEnable", GL_DEPTH_TEST);
    call("glDepthFunc", GL_LESS);
    call("glClearColor", 0.f, 0.f, 0.f, 1.f);
    call("glClearDepthf", 1.f);
    call("glClear", GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    call("glUniform1f", z, 0.f);  // the opaque scene, window depth 0.5
    call("glUniform4f", c, 1.f, 0.f, 0.f, 1.f);
    call("glDrawArrays", GL_TRIANGLES, 0, 3);
    // Another framebuffer's work ends the eye framebuffer's render pass.
    GLuint other{};
    call("glGenTextures", 1, &other);
    call("glBindTexture", GL_TEXTURE_2D, other);
    call("glTexStorage2D", GL_TEXTURE_2D, 1, GL_RGBA8, 4, 4);
    call("glBindFramebuffer", GL_FRAMEBUFFER, fbos[1]);
    call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, other, 0);
    call("glClear", GL_COLOR_BUFFER_BIT);
    std::array<std::uint8_t, 64> scratch{};
    call("glReadPixels", 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, scratch.data());
    call("glFinish");
    // The skybox, at the far plane behind the scene: every fragment fails.
    call("glBindFramebuffer", GL_FRAMEBUFFER, fbos[0]);
    call("glUniform1f", z, 0.5f);
    call("glUniform4f", c, 0.f, 1.f, 0.f, 1.f);
    call("glDrawArrays", GL_TRIANGLES, 0, 3);
    call("glDisable", GL_DEPTH_TEST);
    REQUIRE(call("glGetError") == GL_NO_ERROR);
    std::vector<std::uint8_t> pixels(std::size_t(size) * size * 4);
    for (GLint layer = 0; layer < layers; ++layer) {
      CAPTURE(layer);
      call("glBindFramebuffer", GL_FRAMEBUFFER, fbos[1]);
      if (multiview) call("glFramebufferTextureLayer", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, textures[0], 0, layer);
      else call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[0], 0);
      REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
      call("glReadPixels", 0, 0, size, size, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
      std::size_t overwritten = 0;
      for (std::size_t p = 0; p < pixels.size(); p += 4)
        overwritten += pixels[p] != 255 || pixels[p + 1] != 0;
      CHECK(overwritten == 0);
    }
    REQUIRE(call("glGetError") == GL_NO_ERROR);
    call("glBindFramebuffer", GL_FRAMEBUFFER, 0);
    call("glDeleteFramebuffers", 2, fbos);
    call("glDeleteTextures", 2, textures);
    call("glDeleteTextures", 1, &other);
    call("glUseProgram", 0);
    call("glDeleteProgram", program);
    for (auto shader : shaders) call("glDeleteShader", shader);
    CHECK(call("glGetError") == GL_NO_ERROR);
  }
}

namespace {
// Only this isolated CTest changes the host resolver. Forward every call to
// the real driver so invalid command-buffer reuse also reaches validation.
struct BridgeCommands {
  inline static BridgeCommands* active{};
  PFN_vkGetInstanceProcAddr original;
  PFN_vkGetDeviceProcAddr device;
  PFN_vkBeginCommandBuffer begin;
  PFN_vkQueueSubmit submit;
  unsigned records = 0, one_time = 0, submissions = 0, last_count = 0;
  static VkResult VKAPI_CALL on_begin(VkCommandBuffer cmd, const VkCommandBufferBeginInfo* info) {
    ++active->records;
    if (info->flags & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) ++active->one_time;
    return active->begin(cmd, info);
  }
  static VkResult VKAPI_CALL on_submit(VkQueue queue, std::uint32_t count,
                                       const VkSubmitInfo* info, VkFence fence) {
    ++active->submissions;
    active->last_count = count == 1 ? info->commandBufferCount : 0;
    return active->submit(queue, count, info, fence);
  }
  static PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice device, const char* name) {
    if (std::strcmp(name, "vkBeginCommandBuffer") == 0)
      return reinterpret_cast<PFN_vkVoidFunction>(on_begin);
    if (std::strcmp(name, "vkQueueSubmit") == 0)
      return reinterpret_cast<PFN_vkVoidFunction>(on_submit);
    return active->device(device, name);
  }
  static PFN_vkVoidFunction VKAPI_CALL instance_proc(VkInstance instance, const char* name) {
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
      return reinterpret_cast<PFN_vkVoidFunction>(device_proc);
    return active->original(instance, name);
  }
  BridgeCommands() {
    auto& gpu = gfx::gpu_device();
    original = gpu.get_instance_proc_addr;
    device = reinterpret_cast<PFN_vkGetDeviceProcAddr>(original(gpu.instance, "vkGetDeviceProcAddr"));
    begin = reinterpret_cast<PFN_vkBeginCommandBuffer>(device(gpu.device, "vkBeginCommandBuffer"));
    submit = reinterpret_cast<PFN_vkQueueSubmit>(device(gpu.device, "vkQueueSubmit"));
    active = this;
    gpu.get_instance_proc_addr = instance_proc;
  }
  ~BridgeCommands() {
    gfx::gpu_device().get_instance_proc_addr = original;
    active = nullptr;
  }
};
}  // namespace
TEST_CASE("gfx XR bridge recording lifetime" * doctest::skip()) {
  if (!have_angle()) return;
  EglSession egl;
  CopyTarget left(1), right(1);
  const std::array images{left.image, right.image};
  gfx::XrImageDescription desc;
  desc.width = desc.height = 4;
  desc.images = images;
  std::string error;
  auto bridge = gfx::XrImageBridge::create(desc, &error);
  REQUIRE_MESSAGE(bridge, error);
  BridgeCommands commands;
  auto prepare = [&](unsigned index, unsigned value, bool attachment = false) {
    REQUIRE_MESSAGE(bridge->acquire(index, &error), error);
    std::uint64_t begin{}, end{};
    if (bridge->take_gpu_span(index, begin, end)) {
      CHECK(end >= begin);
      CHECK_FALSE(bridge->take_gpu_span(index, begin, end));
    }
    if (attachment) {
      // Switch from transfer writes to an attachment write on this image.
      // ANGLE may release it in a different layout or keep GENERAL throughout.
      GLuint frame{};
      call("glGenFramebuffers", 1, &frame);
      call("glBindFramebuffer", GL_FRAMEBUFFER, frame);
      call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
           GL_TEXTURE_2D, bridge->textures()[index], 0);
      call("glEnable", GL_SCISSOR_TEST);
      for (unsigned row = 0; row < 4; ++row) {
        call("glScissor", 0, row, 4, 1);
        call("glClearColor", float(value + row) / 255.f, 0.f, 0.f, 1.f);
        call("glClear", GL_COLOR_BUFFER_BIT);
      }
      call("glDisable", GL_SCISSOR_TEST);
      call("glBindFramebuffer", GL_FRAMEBUFFER, 0);
      call("glDeleteFramebuffers", 1, &frame);
    } else {
      std::array<std::uint8_t, 64> pixels{};
      for (unsigned i = 0; i < 16; ++i) {
        pixels[4 * i] = std::uint8_t(value + i / 4);
        pixels[4 * i + 3] = 255;
      }
      call("glBindTexture", GL_TEXTURE_2D, bridge->textures()[index]);
      call("glTexSubImage2D", GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    }
    REQUIRE(call("glGetError") == GL_NO_ERROR);
  };
  for (unsigned frame = 0; frame < 6; ++frame) {
    prepare(0, frame * 10, frame == 3);
    const bool flip = frame >= 4;
    const auto before = commands.records;
    REQUIRE_MESSAGE(bridge->release(0, &error, flip), error);
    // The first command used an undefined destination layout. Reversing
    // rows later also requires a new blit, even for the same VkImage.
    if (frame <= 1 || frame == 4) CHECK(commands.records == before + 1);
    CHECK(commands.submissions == frame + 1);
    CHECK(commands.one_time == 1);
    auto bytes = left.read();
    CHECK(bytes[0] == frame * 10 + (flip ? 3 : 0));
    CHECK(bytes[48] == frame * 10 + (flip ? 0 : 3));
  }
  CHECK(commands.records < commands.submissions);
  prepare(0, 61);
  prepare(1, 72);
  REQUIRE(gfx::XrImageBridge::begin_batch());
  const bool first = bridge->release(0, &error, true);
  const bool second = bridge->release(1, &error, false);
  const bool early = bridge->acquire(0, &error);
  const bool finished = gfx::XrImageBridge::end_batch(&error);
  REQUIRE(first);
  REQUIRE(second);
  CHECK_FALSE(early);
  REQUIRE_MESSAGE(finished, error);
  CHECK(commands.submissions == 7);
  CHECK(commands.last_count == 2);
  CHECK(commands.one_time == 2);
  CHECK(left.read()[0] == 64);
  CHECK(right.read()[0] == 72);
  REQUIRE(bridge->acquire(0, &error));
  REQUIRE(bridge->acquire(1, &error));
  CHECK(call("glGetError") == GL_NO_ERROR);
}

TEST_CASE("gfx XR bridge handoff replay" * doctest::skip()) {
  if (!have_angle()) return;
  EglSession egl;
  REQUIRE(xr::install_angle_xr_images());
  auto* provider = xr::xr_images();
  const auto thread = platform::profile_current_thread();
  // Use the real ANGLE provider and Vulkan queue. Change pixels between
  // samples and read them back after each group, outside the timed loop.
  auto run = [&](const char* label, unsigned layers, unsigned width, unsigned target_width,
                 bool flip, unsigned frames, bool alternate = false, bool convert = false) {
    CAPTURE(label);
    xr::ImageDesc desc{GL_RGBA8, VK_FORMAT_R8G8B8A8_UNORM, width, width, layers, 1, 1, 1};
    GLuint texture{}, fbo{};
    REQUIRE(provider->create_ring(desc, {&texture, 1}) == XR_SUCCESS);
    if (width != target_width) desc.host_width = desc.host_height = target_width;
    if (convert) desc.host_format = VK_FORMAT_R8G8B8A8_SRGB;
    CopyTarget target(layers, target_width, target_width, 1, convert ? desc.host_format : desc.vk_format);
    call("glGenFramebuffers", 1, &fbo);
    for (unsigned sample = 0; sample < 8; ++sample) {
      call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
      for (unsigned layer = 0; layer < layers; ++layer) {
        if (layers == 1)
          call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        else
          call("glFramebufferTextureLayer", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture, 0, layer);
        REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        call("glClearColor", sample % 2 ? .5f : .25f, 0.f, float(layer), 1.f);
        call("glClear", GL_COLOR_BUFFER_BIT);
        call("glEnable", GL_SCISSOR_TEST);
        call("glScissor", 0, width / 2, width, width / 2);
        call("glClearColor", 0.f, 1.f, float(layer), 1.f);
        call("glClear", GL_COLOR_BUFFER_BIT);
        call("glDisable", GL_SCISSOR_TEST);
      }
      call("glBindFramebuffer", GL_FRAMEBUFFER, 0);
      REQUIRE(call("glGetError") == GL_NO_ERROR);
      auto copy = [&](unsigned frame) {
        return provider->copy_to_image(texture, target.image, desc, 0,
                                       alternate ? (frame % 2) != 0 : flip);
      };
      REQUIRE(copy(0) == XR_SUCCESS);
      XrResult result = XR_SUCCESS;
      std::uint64_t begin{}, end{};
      const bool timed = platform::profile_cpu_time(thread, begin);
      const auto start = std::chrono::steady_clock::now();
      for (unsigned i = 0; i < frames && result == XR_SUCCESS; ++i) result = copy(i);
      const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
      const double cpu = timed && platform::profile_cpu_time(thread, end) && end >= begin ?
          static_cast<double>(end - begin) / frames : -1.0;
      REQUIRE(result == XR_SUCCESS);
      const auto bytes = target.read();
      const bool reversed = alternate ? ((frames - 1) % 2) != 0 : flip;
      for (unsigned layer = 0; layer < layers; ++layer) {
        for (unsigned row : {0u, target_width - 1}) {
          const auto p = (layer * target_width + row) * target_width * 4;
          const bool green = reversed ? row == 0 : row != 0;
          const int red = sample % 2 ? (convert ? 188 : 128) : (convert ? 137 : 64);
          CHECK(std::abs(int(bytes[p]) - (green ? 0 : red)) <= 2);
          CHECK(bytes[p + 1] == (green ? 255 : 0));
          CHECK(bytes[p + 2] == (layer ? 255 : 0));
          CHECK(bytes[p + 3] == 255);
        }
      }
      std::printf("XRBRIDGE %s %u %u %u %u %u %.3f %.3f\n", label, sample,
                  layers, width, target_width, frames, elapsed.count() / frames, cpu);
    }
    REQUIRE(provider->release_images({&target.image, 1}) == XR_SUCCESS);
    call("glDeleteFramebuffers", 1, &fbo);
    provider->destroy_ring({&texture, 1});
    CHECK(call("glGetError") == GL_NO_ERROR);
  };
  run("flip", 1, 48, 48, true, 32);
  run("upright", 1, 48, 48, false, 32);
  run("stereo", 2, 48, 48, true, 24);
  run("stereo_upright", 2, 48, 48, false, 24);
  run("alternate", 1, 48, 48, false, 32, true);
  run("scale", 2, 144, 72, false, 16);
  run("convert", 1, 48, 48, false, 24, false, true);
  run("large", 1, 768, 768, false, 16);
  run("large_stereo", 2, 512, 512, false, 16);
}

TEST_CASE("gfx VrApi preserves sRGB-encoded RGBA8 eyes through ANGLE") {
  if (!have_angle()) return;
  EglSession egl;
  REQUIRE(xr::install_angle_xr_images());
  auto *provider = xr::xr_images();
  for (unsigned layers : {1u, 2u}) {
    CAPTURE(layers);
    xr::ImageDesc desc{GL_RGBA8, VK_FORMAT_R8G8B8A8_UNORM, 4, 4, layers, 1, 1, 1};
    GLuint texture{}, fbo{};
    REQUIRE(provider->create_ring(desc, {&texture, 1}) == XR_SUCCESS);
    call("glGenFramebuffers", 1, &fbo);
    call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
    for (unsigned layer = 0; layer < layers; ++layer) {
      if (layers == 1)
        call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
      else
        call("glFramebufferTextureLayer", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture, 0, layer);
      REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
      call("glClearColor", .25f, .5f, layer ? .25f : .75f, .5f);
      call("glClear", GL_COLOR_BUFFER_BIT);
    }
    call("glBindFramebuffer", GL_FRAMEBUFFER, 0);
    call("glDeleteFramebuffers", 1, &fbo);
    desc.encoded_srgb = true;
    for (unsigned size : {4u, 2u}) {
      desc.host_width = desc.host_height = size;
      CopyTarget target(layers, size, size, 1, VK_FORMAT_R8G8B8A8_SRGB);
      REQUIRE(provider->copy_to_image(texture, target.image, desc, 0, true) == XR_SUCCESS);
      const auto bytes = target.read();
      for (unsigned layer = 0; layer < layers; ++layer) {
        const auto p = layer * size * size * 4;
        CHECK(std::abs(int(bytes[p]) - 64) <= 2);
        CHECK(std::abs(int(bytes[p + 1]) - 128) <= 2);
        CHECK(std::abs(int(bytes[p + 2]) - (layer ? 64 : 191)) <= 2);
        CHECK(std::abs(int(bytes[p + 3]) - 128) <= 1);
      }
      REQUIRE(provider->release_images({&target.image, 1}) == XR_SUCCESS);
    }
    provider->destroy_ring({&texture, 1});
    CHECK(call("glGetError") == GL_NO_ERROR);
  }
}

TEST_CASE("gfx XR staging exports every GLES ring layer for Vulkan and hands it back") {
  // OpenXR GLES chains stage the ring into per-layer exported images that the
  // host copy reads directly (a Beat Saber report ran out of VRAM with four
  // copies per eye chain). Everything is allocated at creation.
  if (!have_angle()) return;
  EglSession egl;
  REQUIRE(xr::install_angle_xr_images());
  auto* provider = xr::xr_images();
  xr::ImageDesc description{GL_RGBA8, VK_FORMAT_R8G8B8A8_UNORM, 4, 4, 2, 1, 1, 1};
  GLuint texture{};
  REQUIRE(provider->create_ring(description, {&texture, 1}) == XR_SUCCESS);
  xr::StagedImage slot;
  const std::array<std::uint32_t, 1> names{texture};
  REQUIRE(provider->create_staging(description, names, {&slot, 1}) == XR_SUCCESS);
  REQUIRE(slot.layers.size() == 2);
  CHECK(slot.layouts.size() == 2);
  CHECK_FALSE(slot.staged);
  CHECK(slot.layers[0] != slot.layers[1]);
  // A texture of another owner is refused, not staged.
  GLuint foreign{};
  call("glGenTextures", 1, &foreign);
  call("glBindTexture", GL_TEXTURE_2D_ARRAY, foreign);
  call("glTexStorage3D", GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, 4, 4, 2);
  CHECK(XR_FAILED(provider->stage(foreign, slot, description)));
  call("glDeleteTextures", 1, &foreign);
  GLuint fbo{};
  call("glGenFramebuffers", 1, &fbo);
  call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
  for (int frame = 0; frame < 3; ++frame) {
    CAPTURE(frame);
    for (GLint layer = 0; layer < 2; ++layer) {
      call("glFramebufferTextureLayer", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture, 0, layer);
      REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
      call("glClearColor", layer == 0 ? 1.0f : 0.0f, layer == 1 ? 1.0f : 0.0f, float(frame % 2), 1.0f);
      call("glClear", GL_COLOR_BUFFER_BIT);
      // GL row 3, the top of a GLES framebuffer.
      call("glEnable", GL_SCISSOR_TEST);
      call("glScissor", 0, 3, 4, 1);
      call("glClearColor", 0.0f, 0.0f, 1.0f, 1.0f);
      call("glClear", GL_COLOR_BUFFER_BIT);
      call("glDisable", GL_SCISSOR_TEST);
    }
    REQUIRE(provider->stage(texture, slot, description) == XR_SUCCESS);
    CHECK(slot.staged);
    for (std::uint32_t layer = 0; layer < 2; ++layer) {
      CAPTURE(layer);
      CopyTarget target(1);
      auto bytes = target.read(nullptr, slot.layers[layer], slot.layouts[layer]);
      // Staging keeps GLES rows: GL row y is image row y.
      for (std::size_t p = 0; p < 64; p += 4) {
        const bool top = p >= 48;
        CHECK(bytes[p] == (!top && layer == 0 ? 255 : 0));
        CHECK(bytes[p + 1] == (!top && layer == 1 ? 255 : 0));
        CHECK(bytes[p + 2] == (top ? 255 : (frame % 2) * 255));
        CHECK(bytes[p + 3] == 255);
      }
    }
  }
  call("glBindFramebuffer", GL_FRAMEBUFFER, 0);
  call("glDeleteFramebuffers", 1, &fbo);
  provider->destroy_staging({&slot, 1});
  CHECK(slot.layers.empty());
  CHECK_FALSE(slot.staged);
  provider->destroy_ring({&texture, 1});
  // Venture's own GL work leaves the guest's error state untouched.
  CHECK(call("glGetError") == GL_NO_ERROR);
}

TEST_CASE("gfx GLES cube rings allocate and stage each face for Vulkan") {
  // VrApi and OpenXR cube chains (Art Plunge's Gear VR OVRPlugin asks for a 1x1 sRGB cube): a cube map in GLES,
  // staged as one exported image per face, +X to -Z, as the host copy reads a cube's layers.
  if (!have_angle()) return;
  EglSession egl;
  REQUIRE(xr::install_angle_xr_images());
  auto* provider = xr::xr_images();
  xr::ImageDesc description{GL_RGBA8, VK_FORMAT_R8G8B8A8_UNORM, 4, 4, 1, 1, 1, 6};
  GLuint texture{};
  REQUIRE(provider->create_ring(description, {&texture, 1}) == XR_SUCCESS);
  CHECK(provider->owns_texture(texture, description));
  xr::StagedImage slot;
  const std::array<std::uint32_t, 1> names{texture};
  REQUIRE(provider->create_staging(description, names, {&slot, 1}) == XR_SUCCESS);
  REQUIRE(slot.layers.size() == 6);
  GLuint fbo{};
  call("glGenFramebuffers", 1, &fbo);
  call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
  for (GLenum face = 0; face < 6; ++face) {
    call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face,
         texture, 0);
    REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    call("glClearColor", float(face * 40) / 255.0f, 0.0f, 1.0f, 1.0f);
    call("glClear", GL_COLOR_BUFFER_BIT);
  }
  call("glBindFramebuffer", GL_FRAMEBUFFER, 0);
  call("glDeleteFramebuffers", 1, &fbo);
  REQUIRE(provider->stage(texture, slot, description) == XR_SUCCESS);
  for (std::uint32_t face = 0; face < 6; ++face) {
    CAPTURE(face);
    CopyTarget target(1);
    auto bytes = target.read(nullptr, slot.layers[face], slot.layouts[face]);
    CHECK(int(bytes[0]) == int(face * 40));
    CHECK(int(bytes[2]) == 255);
  }
  provider->destroy_staging({&slot, 1});
  provider->destroy_ring({&texture, 1});
  CHECK(call("glGetError") == GL_NO_ERROR);
}

TEST_CASE("gfx guest sample limits match Quest's 4x MSAA") {
  if (!have_angle()) return;
  EglSession egl(3, false);
  for (GLenum name : {GL_MAX_SAMPLES, GL_MAX_COLOR_TEXTURE_SAMPLES, GL_MAX_DEPTH_TEXTURE_SAMPLES,
                      GL_MAX_INTEGER_SAMPLES}) {
    GLint value = -1;
    call("glGetIntegerv", name, &value);
    CHECK(value >= 1);
    CHECK(value <= 4);
    std::int64_t wide = -1;
    call("glGetInteger64v", name, &wide);
    CHECK(wide == value);
  }
  GLint max = 0;
  call("glGetIntegerv", GL_MAX_SAMPLES, &max);
  CHECK(max == 4);  // every PC GPU ANGLE runs on offers 4x
  GLint count = -1;
  call("glGetInternalformativ", GL_RENDERBUFFER, GL_RGBA8, GL_NUM_SAMPLE_COUNTS, 1, &count);
  REQUIRE(count >= 1);
  std::array<GLint, 8> samples{};
  samples.fill(-1);
  call("glGetInternalformativ", GL_RENDERBUFFER, GL_RGBA8, GL_SAMPLES, GLsizei(samples.size()), samples.data());
  CHECK(samples[0] == 4);
  for (GLint i = 0; i < count; ++i) CHECK(samples[i] <= 4);
  CHECK(samples[count] == -1);
  CHECK(call("glGetError") == GL_NO_ERROR);
}

TEST_CASE("gfx guest no-error contexts follow KHR_no_error over validated ANGLE") {
  if (!have_angle()) return;
  EglSession egl(3, true);
  const auto* extensions = g2h<const char>(call("eglQueryString", egl.display, EGL_EXTENSIONS));
  REQUIRE(extensions);
  CHECK(gfx::has_extension(extensions, "EGL_KHR_create_context_no_error"));
  GLint flags{};
  call("glGetIntegerv", GL_CONTEXT_FLAGS, &flags);
  CHECK((flags & GL_CONTEXT_FLAG_NO_ERROR_BIT_KHR) != 0);
  // Unity's ClearBuffer on a pooled, never-allocated buffer: binds 0, maps,
  // and writes unconditionally. Errors are undefined behaviour here; the
  // write must land somewhere harmless, as on Quest's no-error driver.
  call("glBindBuffer", GL_COPY_WRITE_BUFFER, 0);
  auto* scratch = g2h<std::uint8_t>(call("glMapBufferRange", GL_COPY_WRITE_BUFFER, 0, 4096,
                                         GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT));
  REQUIRE(scratch);
  std::memset(scratch, 0, 4096);
  CHECK(call("glUnmapBuffer", GL_COPY_WRITE_BUFFER) == GL_TRUE);
  CHECK(call("glGetError") == GL_NO_ERROR);
  // Also with GL_OUT_OF_MEMORY pending: a Beat Saber report crashed in a
  // memcpy to the null map that followed one. The error is still reported.
  gfx::gl_error(GL_OUT_OF_MEMORY);
  scratch = g2h<std::uint8_t>(call("glMapBufferRange", GL_COPY_WRITE_BUFFER, 0, 160,
                                   GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT));
  REQUIRE(scratch);
  std::memset(scratch, 0, 160);
  CHECK(call("glUnmapBuffer", GL_COPY_WRITE_BUFFER) == GL_TRUE);
  CHECK(call("glGetError") == GL_OUT_OF_MEMORY);
  CHECK(call("glGetError") == GL_NO_ERROR);
  // Real maps are untouched, also after a discarded map left on the target.
  GLuint buffer{};
  call("glGenBuffers", 1, &buffer);
  call("glBindBuffer", GL_ARRAY_BUFFER, 0);
  REQUIRE(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, 16, GL_MAP_WRITE_BIT) != 0);
  call("glBindBuffer", GL_ARRAY_BUFFER, buffer);
  call("glBufferData", GL_ARRAY_BUFFER, 16, 0, GL_DYNAMIC_DRAW);
  auto* data = g2h<std::uint8_t>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, 16, GL_MAP_WRITE_BIT));
  REQUIRE(data);
  std::memset(data, 0x5a, 16);
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  GLint mapped = -1;
  call("glGetBufferParameteriv", GL_ARRAY_BUFFER, GL_BUFFER_MAPPED, &mapped);
  CHECK(mapped == GL_FALSE);
  data = g2h<std::uint8_t>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, 16, GL_MAP_READ_BIT));
  REQUIRE(data);
  CHECK(std::all_of(data, data + 16, [](std::uint8_t b) { return b == 0x5a; }));
  CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
  CHECK(call("glGetError") == GL_NO_ERROR);
  // EGL_KHR_create_context_no_error: BAD_MATCH for a share group mismatch and
  // for no-error debug or robustness contexts; only TRUE/FALSE are values.
  auto refused = [&](EGLContext share, std::initializer_list<EGLint> list) {
    std::vector<EGLint> attrs{EGL_CONTEXT_CLIENT_VERSION, 3};
    attrs.insert(attrs.end(), list);
    attrs.push_back(EGL_NONE);
    return call("eglCreateContext", egl.display, egl.config, share, attrs.data()) == 0 ? call("eglGetError") : 0;
  };
  CHECK(refused(egl.context, {}) == EGL_BAD_MATCH);
  CHECK(refused(egl.context, {EGL_CONTEXT_OPENGL_NO_ERROR_KHR, EGL_FALSE}) == EGL_BAD_MATCH);
  CHECK(refused(0, {EGL_CONTEXT_OPENGL_NO_ERROR_KHR, EGL_TRUE, EGL_CONTEXT_FLAGS_KHR,
                    EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR}) == EGL_BAD_MATCH);
  CHECK(refused(0, {EGL_CONTEXT_OPENGL_NO_ERROR_KHR, EGL_TRUE,
                    EGL_CONTEXT_OPENGL_ROBUST_ACCESS_EXT, EGL_TRUE}) == EGL_BAD_MATCH);
  CHECK(refused(0, {EGL_CONTEXT_OPENGL_NO_ERROR_KHR, 2}) == EGL_BAD_ATTRIBUTE);
  std::thread worker([&] {
    const EGLint no_error[] = {EGL_CONTEXT_CLIENT_VERSION, 3,
                               EGL_CONTEXT_OPENGL_NO_ERROR_KHR, EGL_TRUE, EGL_NONE};
    auto shared = g2h(call("eglCreateContext", egl.display, egl.config, egl.context, no_error));
    REQUIRE(shared);
    REQUIRE(call("eglMakeCurrent", egl.display, 0, 0, shared) == EGL_TRUE);
    CHECK(call("glIsBuffer", buffer) == GL_TRUE);
    CHECK(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, 16, GL_MAP_WRITE_BIT) != 0);
    CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
    CHECK(call("glGetError") == GL_NO_ERROR);
    // A validated context keeps the defined errors.
    const EGLint validated[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    auto plain = g2h(call("eglCreateContext", egl.display, egl.config, 0, validated));
    REQUIRE(plain);
    REQUIRE(call("eglMakeCurrent", egl.display, 0, 0, plain) == EGL_TRUE);
    CHECK(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, 16, GL_MAP_WRITE_BIT) == 0);
    CHECK(call("glGetError") == GL_INVALID_OPERATION);
    CHECK(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_FALSE);
    CHECK(call("glGetError") == GL_INVALID_OPERATION);
    call("eglReleaseThread");
    call("eglDestroyContext", egl.display, shared);
    call("eglDestroyContext", egl.display, plain);
  });
  worker.join();
  GLint binding{};
  call("glGetIntegerv", GL_ARRAY_BUFFER_BINDING, &binding);
  CHECK(binding == static_cast<GLint>(buffer));
  call("glDeleteBuffers", 1, &buffer);
}


TEST_CASE("gfx shader repair puts the version line first and keeps line numbers") {
  using venture::gfx::version_first_line;
  CHECK(version_first_line("\n#version 300 es\nin vec4 p;\n") == "#version 300 es\n\nin vec4 p;\n");
  CHECK(version_first_line(" \r\n\n  #version 310 es\r\nout int x;") == "#version 310 es\r\n\n\nout int x;");
  CHECK(version_first_line("\n#version 300 es") == "#version 300 es\n");
  for (const char* kept : {"#version 300 es\nin vec4 p;\n", "  #version 300 es\n", "\nprecision mediump float;\n",
                           "\n// #version 300 es\n", ""})
    CHECK(version_first_line(kept) == kept);
}

TEST_CASE("gfx shader repair accepts Adreno's late extensions and uniform locations") {
  using venture::gfx::adreno_glsl_leniencies;
  const std::string late = "#version 300 es\n#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#endif\n"
                           "#extension GL_OES_EGL_image_external_essl3 : require\nuniform samplerExternalOES t;\n";
  CHECK(adreno_glsl_leniencies(late, false) ==
        "#version 300 es\n#extension GL_OES_EGL_image_external_essl3 : require\n#line 2\n"
        "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#endif\n\nuniform samplerExternalOES t;\n");
  const std::string located = "#version 300 es\r\nlayout(location = 1) uniform vec4 attrs;\r\nout vec4 c;\r\n";
  CHECK(adreno_glsl_leniencies(located, true) == "#version 310 es\r\nlayout(location = 1) uniform vec4 attrs;\r\nout vec4 c;\r\n");
  CHECK(adreno_glsl_leniencies(located, false) == located);
  // Untouched: extensions before code, conditional ones, in/out locations, no version line.
  for (const char* kept : {"#version 300 es\n#extension GL_OES_EGL_image_external : enable\nprecision mediump float;\n",
                           "#version 300 es\nprecision mediump float;\n#ifdef X\n#extension GL_EXT_a : enable\n#endif\n",
                           "#version 300 es\nlayout (location = 0) out vec4 o;\n",
                           "precision mediump float;\n#extension GL_EXT_a : enable\n", "#version 310 es\nlayout(location=0) uniform int u;"})
    CHECK(adreno_glsl_leniencies(kept, true) == kept);
}

TEST_CASE("gfx shader repair gives fragment shaders a default float precision") {
  using venture::gfx::default_float_precision;
  CHECK(default_float_precision("\n    uniform sampler2D t;\n    void main() {}\n") ==
        "\n    precision highp float; uniform sampler2D t;\n    void main() {}\n");
  CHECK(default_float_precision("#version 300 es\n#extension GL_EXT_a : enable\n// c\r\n#ifdef X\nint x;\n#endif\nout vec4 o;\n") ==
        "#version 300 es\n#extension GL_EXT_a : enable\n// c\r\n#ifdef X\nint x;\n#endif\nprecision highp float; out vec4 o;\n");
  // Untouched: a precision statement anywhere, even conditional; no code.
  for (const char* kept : {"#version 300 es\n#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#endif\nout vec4 o;\n",
                           "out vec4 o;\n  precision mediump float;\n", "#version 300 es\n", ""})
    CHECK(default_float_precision(kept) == kept);
}

TEST_CASE("gfx integer varying repair preserves stage interfaces") {
  using venture::gfx::flat_integer_varyings;
  const std::string source = "#version 310 es\nout highp uint eye;\nin highp uint attribute;\nout vec4 color;\n"
                             "flat out int ready;\nvoid f(out int argument) {}\n";
  const auto vertex = flat_integer_varyings(source, true);
  CHECK(vertex.find("flat out highp uint eye;") != std::string::npos);
  CHECK(vertex.find("\nin highp uint attribute;") != std::string::npos);
  CHECK(vertex.find("out vec4 color;") != std::string::npos);
  CHECK(vertex.find("flat flat") == std::string::npos);
  CHECK(vertex.find("void f(out int argument) {}") != std::string::npos);
  CHECK(flat_integer_varyings(vertex, true) == vertex);
  const auto fragment = flat_integer_varyings(source, false);
  CHECK(fragment.find("flat in highp uint attribute;") != std::string::npos);
  CHECK(fragment.find("\nout highp uint eye;") != std::string::npos);
  CHECK(flat_integer_varyings("layout(location=2) out mediump uvec4 data[2];\n", true) ==
        "layout(location=2) flat out mediump uvec4 data[2];\n");
  CHECK(flat_integer_varyings("  smooth out ivec2 cell;\r\n", true) == "  flat out ivec2 cell;\r\n");
  CHECK(flat_integer_varyings("out uint eye;", true) == "flat out uint eye;");
  // Untouched: interface blocks, floats, the other stage, flat already, num_views.
  for (const char* kept : {"out Block { uint eye; } block;\n", "out highp vec4 color;\n", "in uint eye;\n",
                           "flat out uint eye;\n", "layout(num_views=2) in;\n", "out uintx eye;\n",
                           "#version 100\nvarying highp float v;\n", ""})
    CHECK(flat_integer_varyings(kept, true) == kept);
}
TEST_CASE("gfx integer varyings without flat compile, link and render through the guest's glShaderSource") {
  if (!have_angle()) return;
  EglSession egl;
  const char* sources[]{
      "#version 300 es\nout highp uint eye;\n"
      "void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);eye=1u;}\n",
      "#version 300 es\nprecision highp float;\nin highp uint eye;\nout vec4 color;\n"
      "void main(){color=vec4(0.,eye==1u?1.:0.,0.,1.);}\n"};
  GLuint shaders[2];
  const auto program = static_cast<GLuint>(call("glCreateProgram"));
  for (int i = 0; i < 2; ++i) {
    shaders[i] = static_cast<GLuint>(call("glCreateShader", i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER));
    call("glShaderSource", shaders[i], 1, &sources[i], 0);
    call("glCompileShader", shaders[i]);
    GLint compiled{};
    call("glGetShaderiv", shaders[i], GL_COMPILE_STATUS, &compiled);
    REQUIRE(compiled);
    call("glAttachShader", program, shaders[i]);
  }
  call("glLinkProgram", program);
  GLint linked{};
  call("glGetProgramiv", program, GL_LINK_STATUS, &linked);
  REQUIRE(linked);
  call("glUseProgram", program);
  GLuint texture{}, fbo{};
  call("glGenTextures", 1, &texture);
  call("glBindTexture", GL_TEXTURE_2D, texture);
  call("glTexStorage2D", GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
  call("glGenFramebuffers", 1, &fbo);
  call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
  call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  call("glViewport", 0, 0, 1, 1);
  call("glDrawArrays", GL_TRIANGLES, 0, 3);
  std::array<std::uint8_t, 4> pixel{};
  call("glReadPixels", 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
  CHECK(pixel[0] == 0);
  CHECK(pixel[1] == 255);
  CHECK(pixel[2] == 0);
  CHECK(pixel[3] == 255);
  call("glDeleteFramebuffers", 1, &fbo);
  call("glDeleteTextures", 1, &texture);
  call("glDeleteProgram", program);
  for (auto shader : shaders) call("glDeleteShader", shader);
  CHECK(call("glGetError") == GL_NO_ERROR);
}

TEST_CASE("gfx varyings whose interpolation differs between stages link, and the fragment shader's qualifier decides") {
  // Adreno and Mali link a flat vertex output to a smooth fragment input and the reverse (Thumper's io_slice_index);
  // the fragment shader's qualifier decides, as in desktop GL 4.3 and Vulkan.
  if (!have_angle()) return;
  EglSession egl;
  const auto draw = [](const char* vertex_qualifier, const char* fragment_qualifier) {
    const std::string vs = std::string("#version 300 es\n") + vertex_qualifier +
                           " out highp float v;\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
                           "gl_Position=vec4(p*2.-1.,0,1);v=gl_VertexID==2?1.:0.;}\n";
    const std::string fs = std::string("#version 300 es\nprecision highp float;\n") + fragment_qualifier +
                           " in highp float v;\nout vec4 color;\nvoid main(){color=vec4(v,0.,0.,1.);}\n";
    const char* sources[]{vs.c_str(), fs.c_str()};
    GLuint shaders[2];
    const auto program = static_cast<GLuint>(call("glCreateProgram"));
    for (int i = 0; i < 2; ++i) {
      shaders[i] = static_cast<GLuint>(call("glCreateShader", i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER));
      call("glShaderSource", shaders[i], 1, &sources[i], 0);
      call("glCompileShader", shaders[i]);
      GLint compiled{};
      call("glGetShaderiv", shaders[i], GL_COMPILE_STATUS, &compiled);
      REQUIRE(compiled);
      call("glAttachShader", program, shaders[i]);
    }
    call("glLinkProgram", program);
    GLint linked{};
    call("glGetProgramiv", program, GL_LINK_STATUS, &linked);
    if (!linked) {
      char log[512]{};
      call("glGetProgramInfoLog", program, GLsizei(sizeof log), 0, log);
      MESSAGE(vertex_qualifier, " -> ", fragment_qualifier, ": ", log);
    }
    REQUIRE(linked);
    call("glUseProgram", program);
    GLuint texture{}, fbo{};
    call("glGenTextures", 1, &texture);
    call("glBindTexture", GL_TEXTURE_2D, texture);
    call("glTexStorage2D", GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
    call("glGenFramebuffers", 1, &fbo);
    call("glBindFramebuffer", GL_FRAMEBUFFER, fbo);
    call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    REQUIRE(call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    call("glViewport", 0, 0, 1, 1);
    call("glDrawArrays", GL_TRIANGLES, 0, 3);
    std::array<std::uint8_t, 4> pixel{};
    call("glReadPixels", 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    call("glDeleteFramebuffers", 1, &fbo);
    call("glDeleteTextures", 1, &texture);
    call("glDeleteProgram", program);
    for (auto shader : shaders) call("glDeleteShader", shader);
    CHECK(call("glGetError") == GL_NO_ERROR);
    return int(pixel[0]);
  };
  // The pixel centre sees a quarter of the last (provoking) vertex's 1 when smooth, all of it when flat.
  const int smooth = draw("smooth", "smooth");
  CHECK(smooth > 40);
  CHECK(smooth < 90);
  CHECK(draw("flat", "flat") == 255);
  CHECK(std::abs(draw("flat", "smooth") - smooth) <= 1);
  CHECK(draw("smooth", "flat") == 255);
  CHECK(draw("", "flat") == 255);
}

TEST_SUITE_END();


TEST_CASE("Anisotropic filtering: the chosen level on any GPU, and only mipmapped linear samplers are raised") {
  using namespace venture::gfx;
  VkPhysicalDeviceProperties discrete{}, integrated{};
  discrete.deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
  discrete.limits.maxSamplerAnisotropy = 16;
  integrated.deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
  integrated.limits.maxSamplerAnisotropy = 16;
  VkPhysicalDeviceFeatures features{}, none{};
  features.samplerAnisotropy = VK_TRUE;
  // 16x unless off or another level (the launcher's default on every machine).
  CHECK(parse_anisotropy("") == 16);
  CHECK(parse_anisotropy("auto") == 16);
  CHECK(parse_anisotropy("off") == 0);
  CHECK(parse_anisotropy("4") == 4);
  CHECK(parse_anisotropy("16") == 16);
  CHECK(parse_anisotropy("32") == 16);
  CHECK(anisotropy_level(16, discrete, features) == 16);
  CHECK(anisotropy_level(16, integrated, features) == 16);
  CHECK(anisotropy_level(2, integrated, features) == 2);
  CHECK(anisotropy_level(0, discrete, features) == 0);
  CHECK(anisotropy_level(16, discrete, none) == 0);
  discrete.limits.maxSamplerAnisotropy = 8;
  CHECK(anisotropy_level(16, discrete, features) == 8);

  VkSamplerCreateInfo base{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  base.magFilter = base.minFilter = VK_FILTER_LINEAR;
  base.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
  base.maxLod = VK_LOD_CLAMP_NONE;
  auto info = base;
  CHECK(raise_anisotropy(info, 16));
  CHECK(info.anisotropyEnable == VK_TRUE);
  CHECK(info.maxAnisotropy == 16);
  info = base;
  info.anisotropyEnable = VK_TRUE;
  info.maxAnisotropy = 2;
  CHECK(raise_anisotropy(info, 16));
  CHECK(info.maxAnisotropy == 16);
  info.maxAnisotropy = 16;
  CHECK_FALSE(raise_anisotropy(info, 8));  // the game asked for more
  CHECK(info.maxAnisotropy == 16);
  info = base;
  CHECK_FALSE(raise_anisotropy(info, 0));
  info.minFilter = VK_FILTER_NEAREST;
  CHECK_FALSE(raise_anisotropy(info, 16));
  info = base;
  info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;  // The Climb 2's hands and menu text
  CHECK_FALSE(raise_anisotropy(info, 16));
  info = base;
  info.compareEnable = VK_TRUE;  // a shadow map
  CHECK_FALSE(raise_anisotropy(info, 16));
  info = base;
  info.maxLod = 0.25f;  // ANGLE's unmipmapped GL texture
  CHECK_FALSE(raise_anisotropy(info, 16));
  info = base;
  info.unnormalizedCoordinates = VK_TRUE;
  CHECK_FALSE(raise_anisotropy(info, 16));
  VkSamplerReductionModeCreateInfo reduction{VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO};
  reduction.reductionMode = VK_SAMPLER_REDUCTION_MODE_MAX;
  info = base;
  info.pNext = &reduction;
  CHECK_FALSE(raise_anisotropy(info, 16));
  reduction.reductionMode = VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE;
  CHECK(raise_anisotropy(info, 16));
}
TEST_CASE("Foveation: full rate in the middle, half then quarter towards the edges, by level") {
  using namespace venture::gfx::foveation;
  CHECK(parse_mode("") == Mode::dynamic);
  CHECK(parse_mode("dynamic") == Mode::dynamic);
  CHECK(parse_mode("fixed") == Mode::fixed);
  CHECK(parse_mode("off") == Mode::off);
  // Venture's level whatever the game asks for: High following the gaze,
  // Medium fixed.
  CHECK(effective_level(Level::none, false) == Level::medium);
  CHECK(effective_level(Level::low, false) == Level::medium);
  CHECK(effective_level(Level::high, false) == Level::medium);
  CHECK(effective_level(Level::low, true) == Level::high);
  CHECK(effective_level(Level::medium, true) == Level::high);
  // Each mode's strength: dynamic's while the gaze drives the pattern, fixed's otherwise.
  CHECK(effective_level(Level::high, true, Level::high, Level::low) == Level::low);
  CHECK(effective_level(Level::none, false, Level::low, Level::high) == Level::low);
  CHECK(effective_level(Level::none, true, Level::low) == Level::high);
  CHECK(parse_level("medium") == Level::medium);
  CHECK(parse_level("auto") == Level::none);
  CHECK(parse_level("") == Level::none);
  const float d = 3.14159265f / 180;
  const Fov fov{-52 * d, 42 * d, 43 * d, -50 * d};  // about a Quest 3 left eye
  const Centre ahead{};
  Pattern pattern{Level::medium, false, 0};
  // Straight ahead is full rate, the far corner (66 degrees out) 4x2 at
  // Medium; Low stops at 2x2 and High reaches 4x4 there.
  const float cu = std::tan(52 * d) / (std::tan(52 * d) + std::tan(42 * d));
  const float cv = std::tan(43 * d) / (std::tan(43 * d) + std::tan(50 * d));
  CHECK(rate_at(pattern, fov, ahead, cu, cv) == Rate::full);
  CHECK(rate_at(pattern, fov, ahead, 0, 1) == Rate::eighth_x);
  CHECK(rate_at(Pattern{Level::low, false, 0}, fov, ahead, 0, 1) == Rate::quarter);
  CHECK(rate_at(Pattern{Level::high, false, 0}, fov, ahead, 0, 1) == Rate::sixteenth);
  // Eye-tracked goes coarser closer in: 52 degrees left of the gaze is 4x2
  // (coarser across, the radial axis) at Medium, the corner 4x4.
  CHECK(rate_at(Pattern{Level::medium, true, 0}, fov, ahead, 0, cv) == Rate::eighth_x);
  CHECK(rate_at(Pattern{Level::medium, true, 0}, fov, ahead, 0, 1) == Rate::sixteenth);
  // Half rate along the radial direction.
  bool half_x = false, half_y = false;
  for (float u = 0; u <= 1; u += 0.01f) half_x |= rate_at(pattern, fov, ahead, u, cv) == Rate::half_x;
  for (float v = 0; v <= 1; v += 0.01f) half_y |= rate_at(pattern, fov, ahead, cu, v) == Rate::half_y;
  CHECK(half_x);
  CHECK(half_y);
  CHECK(rate_at(Pattern{Level::none}, fov, ahead, 0, 1) == Rate::full);
  // Higher levels shade fewer fragments; eye-tracked fewer than fixed.
  auto fraction = [&](Level level, bool eye, Centre centre = {}) {
    std::vector<std::uint8_t> rates(200 * 200);
    fill_shading_rates(rates, 200, 200, 16, 16, 3200, 3200, Pattern{level, eye, 0}, fov, centre);
    return shaded_fraction(rates);
  };
  const float low = fraction(Level::low, false), medium = fraction(Level::medium, false),
              high = fraction(Level::high, false);
  CHECK(low == doctest::Approx(0.85).epsilon(0.05));
  CHECK(medium == doctest::Approx(0.67).epsilon(0.05));
  CHECK(high == doctest::Approx(0.54).epsilon(0.05));
  MESSAGE("fixed low/medium/high: " << low << " " << medium << " " << high << ", eye-tracked low/medium/high: "
                                    << fraction(Level::low, true) << " " << fraction(Level::medium, true) << " "
                                    << fraction(Level::high, true));
  CHECK(fraction(Level::medium, true) < medium);
  CHECK(fraction(Level::none, false) == 1);
  // Eye-tracked: the full-rate region follows the gaze.
  const Centre right{std::tan(30 * d), 0, -1};
  pattern = {Level::medium, true, 0};
  const float gaze_u = (std::tan(30 * d) + std::tan(52 * d)) / (std::tan(52 * d) + std::tan(42 * d));
  CHECK(rate_at(pattern, fov, right, gaze_u, cv) == Rate::full);
  CHECK(rate_at(pattern, fov, ahead, gaze_u, cv) != Rate::full);
  // A vertical offset moves the fixed pattern up.
  CHECK(rate_at(Pattern{Level::high, false, 0}, fov, ahead, cu, 0.02f) != Rate::full);
  CHECK(rate_at(Pattern{Level::high, false, 30}, fov, ahead, cu, 0.02f) == Rate::full);
  // Encodings: KHR (log2 w << 2 | log2 h) and density map R8G8.
  CHECK(shading_rate_value(Rate::full) == 0);
  CHECK(shading_rate_value(Rate::half_x) == 4);
  CHECK(shading_rate_value(Rate::half_y) == 1);
  CHECK(shading_rate_value(Rate::quarter) == 5);
  std::uint8_t x = 0, y = 0;
  density_value(Rate::quarter, x, y);
  CHECK((x == 127 && y == 127));
  density_value(Rate::half_y, x, y);
  CHECK((x == 255 && y == 127));
  std::vector<std::uint8_t> densities(8 * 8 * 2);
  fill_densities(densities, 8, 8, Pattern{Level::high, false, 0}, fov, ahead);
  CHECK(densities[0] == 63);  // top-left corner at High: 4 pixels across
  density_value(Rate::eighth_x, x, y);
  CHECK((x == 63 && y == 127));
  CHECK(shading_rate_value(Rate::eighth_x) == 9);
  CHECK(shading_rate_value(Rate::eighth_y) == 6);
  CHECK(shading_rate_value(Rate::sixteenth) == 10);
  // Overlapping views keep the finer size on each axis: 2x1 and 1x2 give 1x1.
  CHECK(finer_rate(shading_rate_value(Rate::half_x), shading_rate_value(Rate::half_y)) == 0);
  CHECK(finer_rate(shading_rate_value(Rate::eighth_x), shading_rate_value(Rate::sixteenth)) == 9);
}
TEST_CASE("Foveation: an eye-tracked map refills fast enough to follow the gaze every frame") {
  using namespace venture::gfx::foveation;
  const float d = 3.14159265f / 180;
  const Fov fov{-52 * d, 42 * d, 43 * d, -50 * d};
  // RateField answers as rate_at does.
  const Centre gaze{std::tan(10 * d), std::tan(-5 * d), -1};
  const Pattern pattern{Level::high, true, 0};
  const RateField field(pattern, fov, gaze);
  for (float u = 0; u <= 1; u += 0.05f)
    for (float v = 0; v <= 1; v += 0.05f) CHECK(field.at(u, v) == rate_at(pattern, fov, gaze, u, v));
  // Two 2800x2856 eyes in 16-pixel texels: a frame's refill on a gaze move.
  const std::uint32_t w = (2800 + 15) / 16, h = (2856 + 15) / 16;
  std::vector<std::uint8_t> rates(std::size_t(w) * h);
  constexpr int kFrames = 50;
  const auto began = std::chrono::steady_clock::now();
  for (int frame = 0; frame < kFrames; ++frame) {
    const Centre moving{std::tan(float(frame % 20) * d), 0, -1};
    for (int eye = 0; eye < 2; ++eye) fill_shading_rates(rates, w, h, 16, 16, 2800, 2856, pattern, fov, moving);
  }
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count() / kFrames;
  MESSAGE("gaze refill of two eyes: " << ms << " ms");
  CHECK(ms < 2.0);  // well under a frame even on a loaded machine
}
