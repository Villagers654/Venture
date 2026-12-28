#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <semaphore>
#include <thread>
#include <vector>

#include "common/environment.h"
#include "core/error.h"
#include "core/guest_storage.h"
#include "core/hle_runtime.h"
#include "core/process.h"
#include "core/thread.h"
#include "gfx/angle.h"
#include "gfx/dispatch.h"
#include "hle/gles/gles_state.h"
#include "fake_cpu.h"
#include "platform/profile.h"

namespace {
using namespace venture;

GuestAddr proc(const char* name) {
  const auto address = gfx::guest_proc_address(name);
  REQUIRE(address);
  return address;
}

template <class... Args>
GuestAddr call(const char* name, Args... args) {
  const std::array<std::uint64_t, sizeof...(Args)> words{std::uint64_t(args)...};
  return GuestThread::adopt_current().call(proc(name), {words, {}}).x0;
}

// Enter EGL through the guest thunks. GuestStorage also gives the 32-bit
// adapters writable low addresses for lists, output handles and pointers.
struct Context {
  GuestStorage data;
  GuestAddr display{}, surface{}, context{}, config{};
  Context() {
    gfx::register_graphics_libraries();
    const auto scratch = data.resize(512);
    std::memset(g2h(scratch), 0, 512);
    const auto attrs = scratch + 64;
    display = call("eglGetDisplay", 0);
    REQUIRE(display);
    REQUIRE(call("eglInitialize", display, scratch, scratch + 4) == EGL_TRUE);
    const EGLint config_attrs[]{EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE,
                                EGL_OPENGL_ES3_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    std::memcpy(g2h(attrs), config_attrs, sizeof(config_attrs));
    REQUIRE(call("eglChooseConfig", display, attrs, scratch + 16, 1, scratch + 8) == EGL_TRUE);
    REQUIRE(*g2h<EGLint>(scratch + 8) == 1);
    config = process_config().isa() == GuestIsa::a32 ?
        *g2h<std::uint32_t>(scratch + 16) : *g2h<std::uint64_t>(scratch + 16);
    const EGLint context_attrs[]{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    std::memcpy(g2h(attrs), context_attrs, sizeof(context_attrs));
    context = call("eglCreateContext", display, config, 0, attrs);
    REQUIRE(context);
    const EGLint surface_attrs[]{EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    std::memcpy(g2h(attrs), surface_attrs, sizeof(surface_attrs));
    surface = call("eglCreatePbufferSurface", display, config, attrs);
    REQUIRE(surface);
    REQUIRE(call("eglMakeCurrent", display, surface, surface, context) == EGL_TRUE);
    REQUIRE(call("glGetString", GL_EXTENSIONS));
  }
  ~Context() {
    call("eglMakeCurrent", display, 0, 0, 0);
    call("eglDestroySurface", display, surface);
    call("eglDestroyContext", display, context);
  }
};

struct Call {
  GuestAddr function;
  std::array<GuestAddr, 7> args;
  bool write_byte = false;
};

// Load each call's words into r0..r3 and the stack, or x0..x6 on A64.
// Map tests change just the first byte, requiring preservation of the rest.
template <class Word>
void replay(const char* label, std::initializer_list<Call> calls, std::uint64_t iterations,
            unsigned arguments = 4) {
  REQUIRE(arguments <= Call{}.args.size());
  constexpr bool arm = sizeof(Word) == 4;
  std::vector<Word> words;
  std::vector<std::uint32_t> code;
  if constexpr (arm) {
    // push {r4-r8,lr} / mov r4,r0 / mov r5,r1
    code = {0xe92d41f0u, 0xe1a04000u, 0xe1a05001u};
    if (arguments > 4) code.push_back(0xe24dd010u);  // sub sp,sp,#16
  } else {
    // stp x19,x20,[sp,#-32]! / str x30,[sp,#16] / mov x19,x0 / mov x20,x1
    code = {0xa9be53f3u, 0xf9000bfeu, 0xaa0003f3u, 0xaa0103f4u};
  }
  const auto loop = static_cast<unsigned>(code.size());
  for (const auto& command : calls) {
    for (unsigned i = 0; i <= arguments; ++i) {
      const auto index = static_cast<unsigned>(words.size());
      const auto value = i == arguments ? command.function : command.args[i];
      REQUIRE(static_cast<Word>(value) == value);
      words.push_back(static_cast<Word>(value));
      if constexpr (arm) {
        const auto reg = i == arguments ? 12 : i < 4 ? i : 6;
        code.push_back(0xe5950000u | (reg << 12) | (index * 4));
        if (reg == 6) code.push_back(0xe58d6000u | ((i - 4) * 4));  // str r6,[sp,#offset]
      } else {
        code.push_back(0xf9400280u | (index << 10) | (i == arguments ? 16 : i));
      }
    }
    code.push_back(arm ? 0xe12fff3cu : 0xd63f0200u);  // blx r12 / blr x16
    if (command.write_byte) {
      if constexpr (arm) code.insert(code.end(), {0xe3500000u, 0x15c04000u});  // cmp / strbne
      else code.insert(code.end(), {0xb4000040u, 0x39000013u});  // cbz / strb
    }
  }
  code.push_back(arm ? 0xe2544001u : 0xf1000673u);  // subs count, count, #1
  const auto delta = loop - static_cast<unsigned>(code.size());
  if constexpr (arm) {
    code.push_back(0x1a000000u | ((delta - 2) & 0xffffffu));  // bne
    if (arguments > 4) code.push_back(0xe28dd010u);  // add sp,sp,#16
    code.insert(code.end(), {0xe1a00004u, 0xe8bd81f0u});  // mov r0,r4 / pop {r4-r8,pc}
  } else {
    code.push_back(0x54000001u | ((delta & 0x7ffffu) << 5));  // b.ne
    code.insert(code.end(), {0xaa1303e0u, 0xf9400bfeu, 0xa8c253f3u, 0xd65f03c0u});
  }
  GuestStorage table;
  const auto data = table.resize(words.size() * sizeof(Word));
  std::memcpy(g2h(data), words.data(), words.size() * sizeof(Word));
  const auto entry = hle::code_stub(code, label);
  auto& thread = GuestThread::adopt_current();
  const auto host = platform::profile_current_thread();
  for (int sample = -1; sample < 8; ++sample) {
    const std::array<std::uint64_t, 2> args{sample < 0 ? 16 : iterations, data};
    std::uint64_t begin{}, end{};
    const bool timed = platform::profile_cpu_time(host, begin);
    const auto start = std::chrono::steady_clock::now();
    const auto result = thread.call(entry, {args, {}});
    const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
    const auto cpu = timed && platform::profile_cpu_time(host, end) && end >= begin ?
        static_cast<double>(end - begin) / args[0] : -1.0;
    REQUIRE(result.x0 == 0);
    REQUIRE(call("glGetError") == GL_NO_ERROR);
    if (sample >= 0)
      std::printf("GLREC %s %s %d %zu %llu %.3f %.3f\n", arm ? "A32" : "A64", label,
                  sample, calls.size(), static_cast<unsigned long long>(iterations),
                  elapsed.count() / iterations, cpu);
  }
}

// Exercise admission directly as well as through the guest loops. A miss
// must leave the caller's registers and pool ready for ordinary dispatch.
template <class Word>
void mapping_admission(GLuint buffer) {
  if (sizeof(Word) == 4 && environment::getenv("VENTURE_TRACE_A32_HLE")) {
    const auto* info = hle::function_at(proc("glMapBufferOES"));
    REQUIRE(info);
    CHECK(info->execution == hle::Execution::RunLoop);
    CHECK_FALSE(info->try_handler);
    return;
  }
  auto state = gfx::current_gl_state();
  REQUIRE(state);
  REQUIRE(state->buffers32);
  auto& group = *state->buffers32;
  auto& thread = GuestThread::adopt_current();
  test::FakeCpu cpu;
  auto invoke = [&](const char* name, bool accept, Word offset = 0, Word length = 0, Word access = 0) {
    const auto* info = hle::function_at(proc(name));
    REQUIRE(info);
    REQUIRE(info->execution == hle::Execution::InJitFp);
    REQUIRE(info->try_handler);
    std::array<Word, 31> args{GL_ARRAY_BUFFER, offset, length, access};
    const auto before = args;
    hle::CallContext ctx(thread, cpu, *info, hle::Registers(args.data()));
    const auto count = group.spare_bytes;
    const bool done = info->try_handler(ctx);
    CAPTURE(name);
    CAPTURE(offset);
    CAPTURE(length);
    CAPTURE(access);
    REQUIRE(done == accept);
    if (!done) {
      CHECK(args == before);
      CHECK(group.spare_bytes == count);
    }
    return args[0];
  };

  auto busy = [&](const char* name) {
    std::binary_semaphore held(0), release(0);
    std::jthread owner([&] {
      std::lock_guard lock(group.lock);
      held.release();
      release.try_acquire_for(std::chrono::seconds(5));
    });
    held.acquire();
    invoke(name, false, GL_WRITE_ONLY_OES);
    release.release();
  };

  // Seed the mirror and then allocate one reusable shadow on the slow path.
  invoke("glMapBufferRange", false, 0, 4096, GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
  for (int i = 0; i < 2; ++i) {
    auto* ptr = g2h(call("glMapBufferOES", GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES));
    REQUIRE(ptr);
    std::memset(ptr, 0x5a, 4096);
    REQUIRE(call("glUnmapBufferOES", GL_ARRAY_BUFFER) == GL_TRUE);
  }
  REQUIRE(group.spare_bytes == 4096);
  REQUIRE(group.spare_shadows.size() == 1);
  auto address = group.spare_shadows.begin()->second.mapped()->shadow->address();
  invoke("glMapBufferRange", false, 0, 32, GL_MAP_READ_BIT);
  invoke("glMapBufferRange", false, 4090, 32, GL_MAP_WRITE_BIT);
  invoke("glMapBufferRange", false, ~Word{}, 32, GL_MAP_WRITE_BIT);
  invoke("glMapBufferRange", false, 0, 32, GL_MAP_WRITE_BIT | GL_MAP_FLUSH_EXPLICIT_BIT);
  invoke("glMapBufferOES", false, GL_READ_ONLY);
  busy("glMapBufferOES");
  group.data.at(buffer).gpu_writable = true;
  invoke("glMapBufferOES", false, GL_WRITE_ONLY_OES);
  group.data.at(buffer).gpu_writable = false;
  group.retired_buffer_names.insert(buffer);
  invoke("glMapBufferOES", false, GL_WRITE_ONLY_OES);
  group.retired_buffer_names.erase(buffer);
  state->callback->guest_calls.store(true);
  invoke("glMapBufferOES", false, GL_WRITE_ONLY_OES);
  state->callback->guest_calls.store(false);
  REQUIRE(group.mappings.empty());
  REQUIRE(invoke("glMapBufferRange", true, 24, 64, GL_MAP_WRITE_BIT) == address);
  CHECK(group.emulated_maps.load() == 1);
  CHECK(group.mappings.at(buffer)->offset == 24);
  CHECK(group.spare_bytes == 0);
  auto bytes = g2h<unsigned char>(address);
  CHECK(bytes[0] == 0x5a);
  bytes[0] = 0x37;
  invoke("glMapBufferOES", false, GL_WRITE_ONLY_OES);
  // When a second map has consumed the last pool entry, retiring this
  // shadow might release guest storage. Leave it to the outer dispatcher.
  busy("glUnmapBuffer");
  auto entry = std::move(group.spare_entry);
  invoke("glUnmapBuffer", false);
  group.spare_entry = std::move(entry);
  CHECK(invoke("glUnmapBuffer", true) == GL_TRUE);
  CHECK(group.spare_bytes == 4096);
  CHECK(group.emulated_maps.load() == 0);
  REQUIRE(invoke("glMapBufferOES", true, GL_WRITE_ONLY_OES) == address);
  CHECK(bytes[23] == 0x5a);
  CHECK(bytes[24] == 0x37);
  CHECK(bytes[25] == 0x5a);
  CHECK(invoke("glUnmapBufferOES", true) == GL_TRUE);
  CHECK(call("glGetError") == GL_NO_ERROR);
}

// Allocate real cube faces and mips through the guest API to vary the number
// of unrelated emulated levels while keeping the measured batch fixed.
template <class Word>
void texture_batch(gfx::GlContextState& state, GLsizei residents) {
  constexpr GLsizei batch = 64;
  constexpr GLenum astc = 0x93B0;  // ASTC 4x4
  GuestStorage storage;
  const auto cubes = storage.resize(sizeof(GLuint) * (residents + batch + 2));
  const auto names = cubes + residents * sizeof(GLuint);
  const auto fbo = names + batch * sizeof(GLuint);
  const auto color = fbo + sizeof(GLuint);
  const auto& levels = state.textures->levels;
  const auto initial = levels.size();
  call("glGenTextures", residents, cubes);
  for (GLsizei i = 0; i < residents; ++i) {
    call("glBindTexture", GL_TEXTURE_CUBE_MAP, g2h<GLuint>(cubes)[i]);
    call("glTexStorage2D", GL_TEXTURE_CUBE_MAP, 4, astc, 8, 8);
  }
  REQUIRE(call("glGetError") == GL_NO_ERROR);
  const auto occupied = initial + residents * 6 * 4;
  REQUIRE(levels.size() == occupied);
  call("glGenFramebuffers", 1, fbo);
  call("glBindFramebuffer", GL_FRAMEBUFFER, *g2h<GLuint>(fbo));
  call("glGenTextures", 1, color);
  call("glBindTexture", GL_TEXTURE_2D, *g2h<GLuint>(color));
  call("glTexStorage2D", GL_TEXTURE_2D, 3, GL_RGBA8, 4, 4);
  call("glGenerateMipmap", GL_TEXTURE_2D);
  REQUIRE(call("glGetError") == GL_NO_ERROR);
  const auto host = platform::profile_current_thread();
  for (int sample = -1; sample < 8; ++sample) {
    auto measure = [&](const char* label, std::size_t calls, auto work) {
      std::uint64_t begin{}, end{};
      const bool timed = platform::profile_cpu_time(host, begin);
      const auto start = std::chrono::steady_clock::now();
      work();
      const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
      const auto cpu = timed && platform::profile_cpu_time(host, end) && end >= begin ?
          static_cast<double>(end - begin) / batch : -1.0;
      REQUIRE(call("glGetError") == GL_NO_ERROR);
      if (sample >= 0)
        std::printf("GLREC %s %s_%d %d %zu %d %.3f %.3f\n", sizeof(Word) == 4 ? "A32" : "A64",
                    label, residents, sample, calls, batch, elapsed.count() / batch, cpu);
    };
    call("glGenTextures", batch, names);
    measure("storage", batch * 2, [&] {
      for (int i = 0; i < batch; ++i) {
        call("glBindTexture", GL_TEXTURE_2D, g2h<GLuint>(names)[i]);
        call("glTexStorage2D", GL_TEXTURE_2D, 3, astc, 4, 4);
      }
    });
    REQUIRE(levels.size() == occupied + batch * 3);
    call("glGenerateMipmap", GL_TEXTURE_2D);
    CHECK(call("glGetError") == GL_INVALID_OPERATION);
    bool complete = true;
    measure("attachment", batch * 2, [&] {
      for (int i = 0; i < batch; ++i) {
        call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
             *g2h<GLuint>(color), 0);
        complete &= call("glCheckFramebufferStatus", GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
      }
    });
    REQUIRE(complete);
    measure("deletion", 1, [&] { call("glDeleteTextures", batch, names); });
    REQUIRE(levels.size() == occupied);
  }
  if (residents) {
    const auto middle = cubes + (residents / 2) * sizeof(GLuint);
    const auto name = *g2h<GLuint>(middle);
    call("glBindTexture", GL_TEXTURE_CUBE_MAP, name);
    call("glTexStorage2D", GL_TEXTURE_CUBE_MAP, 1, GL_RGBA8, 8, 8);
    CHECK(call("glGetError") == GL_INVALID_OPERATION);  // Immutable. Keep all faces.
    REQUIRE(levels.size() == occupied);
    call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
         GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, name, 3);
    call("glClear", GL_COLOR_BUFFER_BIT);
    CHECK(call("glGetError") == GL_INVALID_FRAMEBUFFER_OPERATION);
    CHECK(state.framebuffer_cache.at(*g2h<GLuint>(fbo)));
    call("glDeleteTextures", 1, middle);
    REQUIRE(levels.size() == occupied - 24);
    for (auto i : {-1, 0, 1}) {
      const auto id = g2h<GLuint>(cubes)[residents / 2 + i];
      CHECK(levels.contains({id, GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0}) == (i != 0));
      CHECK(levels.contains({id, GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 3}) == (i != 0));
    }
  }
  call("glBindFramebuffer", GL_FRAMEBUFFER, 0);
  call("glDeleteFramebuffers", 1, fbo);
  call("glDeleteTextures", 1, color);
  call("glDeleteTextures", residents, cubes);  // Includes the already deleted cube.
  CHECK(levels.size() == initial);
  CHECK(call("glGetError") == GL_NO_ERROR);
}

template <class Word>
void egl_admission(const Context& ctx) {
  const bool trace = sizeof(Word) == 4 && environment::getenv("VENTURE_TRACE_A32_HLE");
  for (auto name : {"eglGetError", "eglQueryAPI", "eglGetCurrentDisplay", "eglGetCurrentSurface",
                    "eglGetCurrentContext", "eglGetConfigAttrib", "eglQueryContext", "eglQuerySurface"}) {
    const auto* info = hle::function_at(proc(name));
    REQUIRE(info);
    CAPTURE(name);
    CHECK(info->execution == (trace ? hle::Execution::RunLoop : hle::Execution::InJitFp));
    CHECK(bool(info->try_handler) == !trace);
  }
  if constexpr (sizeof(Word) == 4) {
    for (auto name : {"eglMakeCurrent", "eglQueryString", "eglGetConfigs", "eglClientWaitSync"}) {
      const auto* info = hle::function_at(proc(name));
      REQUIRE(info);
      CHECK(info->execution == hle::Execution::RunLoop);
    }
  }
  if (trace) return;
  // A rejected callback must leave both the register and pending error
  // untouched for the ordinary dispatcher.
  auto state = gfx::current_gl_state();
  REQUIRE(state);
  REQUIRE(state->callback);
  const auto* info = hle::function_at(proc("eglGetError"));
  REQUIRE(info->try_handler);
  test::FakeCpu cpu;
  std::array<Word, 31> args{42};
  hle::CallContext error(GuestThread::adopt_current(), cpu, *info, hle::Registers(args.data()));
  CHECK(call("eglQuerySurface", ctx.display, 0, EGL_WIDTH, ctx.data.address() + 320) == EGL_FALSE);
  state->callback->guest_calls.store(true);
  const bool admitted = info->try_handler(error);
  state->callback->guest_calls.store(false);
  CHECK_FALSE(admitted);
  CHECK(args[0] == 42);
  CHECK(call("eglGetError") == EGL_BAD_SURFACE);
}

template <class Word>
void framebuffer_admission(gfx::GlContextState& state) {
  const auto* edit = hle::function_at(proc("glFramebufferTexture2D"));
  const auto* status = hle::function_at(proc("glCheckFramebufferStatus"));
  REQUIRE(edit);
  REQUIRE(status);
  REQUIRE(edit->try_handler);
  REQUIRE(status->try_handler);
  test::FakeCpu cpu;
  std::array<Word, 31> args{GL_FRAMEBUFFER};
  auto& thread = GuestThread::adopt_current();
  hle::CallContext query(thread, cpu, *status, hle::Registers(args.data()));
  hle::CallContext attach(thread, cpu, *edit, hle::Registers(args.data()));
  state.callback->guest_calls.store(true);
  const bool queried = status->try_handler(query);
  const bool edited = edit->try_handler(attach);
  state.callback->guest_calls.store(false);
  CHECK_FALSE(queried);
  CHECK_FALSE(edited);
  CHECK(args[0] == GL_FRAMEBUFFER);
  if (state.astc_fallback) {
    std::binary_semaphore held(0), release(0);
    std::jthread owner([&] {
      std::lock_guard lock(state.textures->lock);
      held.release();
      (void)release.try_acquire_for(std::chrono::seconds(5));
    });
    held.acquire();
    const bool accepted = status->try_handler(query);
    release.release();
    CHECK_FALSE(accepted);
    CHECK(args[0] == GL_FRAMEBUFFER);
  }
  CHECK(status->try_handler(query));
  CHECK(args[0] == GL_FRAMEBUFFER_COMPLETE);
}

template <class Word>
void egl_queries(const Context& ctx) {
  const auto width = ctx.data.address() + 320;
  const auto version = width + 4, red = width + 8;
  CHECK(call("eglGetCurrentDisplay") == ctx.display);
  CHECK(call("eglGetCurrentContext") == ctx.context);
  CHECK(call("eglGetCurrentSurface", EGL_DRAW) == ctx.surface);
  CHECK(call("eglGetCurrentSurface", EGL_READ) == ctx.surface);
  CHECK(call("eglQueryAPI") == EGL_OPENGL_ES_API);
  CHECK(call("eglGetError") == EGL_SUCCESS);
  CHECK(call("eglQuerySurface", ctx.display, 0, EGL_WIDTH, width) == EGL_FALSE);
  CHECK(call("eglGetError") == EGL_BAD_SURFACE);
  CHECK(call("eglGetError") == EGL_SUCCESS);
  CHECK(call("eglQueryContext", ctx.display, 0, EGL_CONTEXT_CLIENT_VERSION, version) == EGL_FALSE);
  CHECK(call("eglGetCurrentContext") == ctx.context);
  CHECK(call("eglGetError") == EGL_SUCCESS); // successful query clears the earlier error
  CHECK(call("eglGetConfigAttrib", ctx.display, 0, EGL_RED_SIZE, red) == EGL_FALSE);
  CHECK(call("eglGetError") == EGL_BAD_CONFIG);
  if constexpr (sizeof(Word) == 4) {
    // A live token of the wrong kind cannot be used as a surface.
    CHECK(call("eglQuerySurface", ctx.display, ctx.context, EGL_WIDTH, width) == EGL_FALSE);
    CHECK(call("eglGetError") == EGL_BAD_SURFACE);
  }
  replay<Word>("egl_current", {{proc("eglGetCurrentDisplay"), {}},
                              {proc("eglGetCurrentContext"), {}},
                              {proc("eglGetCurrentSurface"), {EGL_DRAW}}}, 2048);
  replay<Word>("egl_error", {{proc("eglGetError"), {}}}, 4096);
  replay<Word>("egl_api", {{proc("eglQueryAPI"), {}}}, 4096);
  replay<Word>("egl_attributes", {{proc("eglGetConfigAttrib"), {ctx.display, ctx.config, EGL_RED_SIZE, red}},
                                 {proc("eglQueryContext"), {ctx.display, ctx.context, EGL_CONTEXT_CLIENT_VERSION, version}},
                                 {proc("eglQuerySurface"), {ctx.display, ctx.surface, EGL_WIDTH, width}}}, 2048);
  REQUIRE(call("eglGetError") == EGL_SUCCESS);
  CHECK(*g2h<EGLint>(width) == 16);
  CHECK(*g2h<EGLint>(version) == 3);
  CHECK(*g2h<EGLint>(red) == 8);
}

template <class Word>
void state_changes(GuestAddr scratch) {
  auto* result = g2h<GLint>(scratch);
  replay<Word>("masks", {{proc("glColorMask"), {1, 0, 1, 0}},
                         {proc("glColorMask"), {0, 1, 0, 1}}}, 32768);
  call("glGetIntegerv", GL_COLOR_WRITEMASK, scratch);
  for (int i = 0; i < 4; ++i) CHECK(result[i] == (i & 1));
  call("glColorMask", 1, 1, 1, 1);
  replay<Word>("capabilities", {{proc("glEnable"), {GL_SCISSOR_TEST}},
                                {proc("glEnable"), {GL_BLEND}},
                                {proc("glDisable"), {GL_BLEND}},
                                {proc("glDisable"), {GL_SCISSOR_TEST}}}, 16384);
  REQUIRE(call("glIsEnabled", GL_SCISSOR_TEST) == GL_FALSE);
  REQUIRE(call("glIsEnabled", GL_BLEND) == GL_FALSE);
  // A debug callback can reenter guest code from an otherwise simple
  // state change. Declining must leave registers and driver state intact.
  const auto* info = hle::function_at(proc("glEnable"));
  REQUIRE(info);
  if (info->try_handler) {
    auto state = gfx::current_gl_state();
    REQUIRE(state);
    std::array<Word, 31> args{GL_BLEND};
    const auto before = args;
    test::FakeCpu cpu;
    hle::CallContext ctx(GuestThread::adopt_current(), cpu, *info, hle::Registers(args.data()));
    const bool previous = state->callback->guest_calls.exchange(true);
    const bool done = info->try_handler(ctx);
    state->callback->guest_calls.store(previous);
    CHECK_FALSE(done);
    CHECK(args == before);
    CHECK(call("glIsEnabled", GL_BLEND) == GL_FALSE);
  }
  replay<Word>("rectangles", {{proc("glViewport"), {0, 0, 16, 16}},
                              {proc("glScissor"), {0, 0, 16, 16}},
                              {proc("glViewport"), {0xfffffffeu, 1, 15, 14}},
                              {proc("glScissor"), {3, 4, 5, 6}}}, 16384);
  call("glGetIntegerv", GL_VIEWPORT, scratch);
  CHECK(result[0] == -2);
  CHECK(result[1] == 1);
  CHECK(result[2] == 15);
  CHECK(result[3] == 14);
  call("glGetIntegerv", GL_SCISSOR_BOX, scratch);
  for (int i = 0; i < 4; ++i) CHECK(result[i] == i + 3);
  call("glViewport", 0, 0, 16, 16);
  call("glScissor", 0, 0, 16, 16);
  REQUIRE(call("glGetError") == GL_NO_ERROR);
  call("glScissor", 0, 0, 0xffffffffu, 1);
  CHECK(call("glGetError") == GL_INVALID_VALUE);
}

// Observe a real registered draw without letting the driver dereference the
// sentinel index address. The range form passes that address in word six.
template <class Word>
void indexed_admission(GuestAddr scratch) {
  const auto* entry = hle::function_at(proc("glDrawRangeElements"));
  REQUIRE(entry);
  REQUIRE(entry->try_handler);
  if (entry->a32 && !entry->a32_plain_words) {
    REQUIRE(environment::getenv("VENTURE_TRACE_A32_HLE"));
    return;  // Trace uses the prepared adapter.
  }
  auto info = *entry;
  static unsigned calls;
  calls = 0;
  const auto observe = +[](GLenum mode, GLuint first, GLuint last, GLsizei count, GLenum type, const void* indices) {
    ++calls;
    CHECK(mode == GL_TRIANGLES);
    CHECK(first == 1);
    CHECK(last == 3);
    CHECK(count == -2);
    CHECK(type == GL_UNSIGNED_SHORT);
    CHECK(reinterpret_cast<std::uintptr_t>(indices) == Word(0x1234fedcba98ull));
  };
  info.user = reinterpret_cast<void*>(observe);
  std::array<Word, 31> args{GL_TRIANGLES, 1, 3, Word(-2), GL_UNSIGNED_SHORT, Word(0x1234fedcba98ull)};
  if constexpr (sizeof(Word) == 4) {
    std::memcpy(g2h(scratch), args.data() + 4, 2 * sizeof(Word));
    args[13] = Word(scratch);
    args[4] = args[5] = 0;  // Must use the stack, not r4/r5.
  }
  const auto before = args;
  auto& thread = GuestThread::adopt_current();
  test::FakeCpu cpu;
  hle::CallContext ctx(thread, cpu, info, hle::Registers(args.data()));
  auto state = gfx::current_gl_state();
  REQUIRE(state);
  const bool previous = state->callback->guest_calls.exchange(true);
  const bool admitted = info.try_handler(ctx);
  state->callback->guest_calls.store(previous);
  CHECK_FALSE(admitted);
  CHECK(args == before);
  CHECK(calls == 0);
  REQUIRE(info.try_handler(ctx));
  CHECK(args == before);
  CHECK(calls == 1);
  for (int i = 0; i < 6; ++i) cpu.set_x(i, args[i]);
  cpu.set_sp(scratch);
  hle::CallContext ordinary(thread, cpu, info);
  REQUIRE(info.try_handler(ordinary));
  CHECK(calls == 2);
  if constexpr (sizeof(Word) == 4) {
    // Two stack words at this address would cross the ILP32 address limit.
    args[13] = 0xfffffffcu;
    const auto saved = *thread.errno_location();
    thread.set_errno(0);
    CHECK(info.try_handler(ctx));
    CHECK(*thread.errno_location() == err::kEFAULT);
    thread.set_errno(saved);
    CHECK(args[0] == UINT32_MAX);
    CHECK(args[1] == UINT32_MAX);
    CHECK(calls == 2);
  }
}

template <class Word>
void benchmark() {
  Context context;
  const auto names = context.data.address() + 256;
  call("glGenBuffers", 2, names);
  const auto a = g2h<GLuint>(names)[0], b = g2h<GLuint>(names)[1];
  REQUIRE(a != 0);
  REQUIRE(b != 0);
  const auto bind = proc("glBindBuffer");
  const auto base = proc("glBindBufferBase");
  if constexpr (sizeof(Word) == 4) {
    if (!environment::getenv("VENTURE_TRACE_A32_HLE")) {
      for (auto entry : {bind, base}) {
        auto info = hle::function_at(entry);
        REQUIRE(info);
        CHECK(info->a32_plain_words);
      }
      auto range = hle::function_at(proc("glBindBufferRange"));
      REQUIRE(range);
      CHECK_FALSE(range->a32_plain_words);
    }
  }
  const auto data = proc("glBufferData");
  const Call map{proc("glMapBufferOES"), {GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES}, true};
  const Call unmap{proc("glUnmapBufferOES"), {GL_ARRAY_BUFFER}};
  const Call bind_a{bind, {GL_ARRAY_BUFFER, a}};
  const Call bind_b{bind, {GL_ARRAY_BUFFER, b}};
  for (const auto name : {a, b}) {
    call("glBindBuffer", GL_ARRAY_BUFFER, name);
    call("glBufferData", GL_ARRAY_BUFFER, 4096, 0, GL_STREAM_DRAW);
  }
  indexed_admission<Word>(names + 64);
  std::puts("GLREC isa case sample calls iterations wall_ns_per_group cpu_ns_per_group");
  state_changes<Word>(names + 48);
  replay<Word>("bind", {bind_a, bind_b}, 20000);
  replay<Word>("indexed", {{base, {GL_UNIFORM_BUFFER, 0, a}}, {base, {GL_UNIFORM_BUFFER, 0, b}}}, 20000);
  call("glBindBuffer", GL_ARRAY_BUFFER, a);
  call("glBindBufferRange", GL_UNIFORM_BUFFER, 0, a, 0, 256);
  call("glGetIntegerv", GL_UNIFORM_BUFFER_BINDING, names + 16);
  REQUIRE(*g2h<GLuint>(names + 16) == a);
  REQUIRE(call("glGetError") == GL_NO_ERROR);
  mapping_admission<Word>(a);
  for (const std::uint32_t size : {256u, 32768u}) {
    GuestStorage initial;
    const auto source = initial.resize(size);
    std::memset(g2h(source), 0x5a, size);
    call("glBufferData", GL_ARRAY_BUFFER, size, source, GL_DYNAMIC_DRAW);
    REQUIRE(call("glMapBufferOES", GL_ARRAY_BUFFER, GL_WRITE_ONLY_OES));
    REQUIRE(call("glUnmapBufferOES", GL_ARRAY_BUFFER) == GL_TRUE);
    const bool small = size == 256;
    replay<Word>(small ? "map" : "map32k", {map, unmap}, small ? 2000 : 160);
    auto check = [&](unsigned char last) {
      auto* bytes = g2h<unsigned char>(call("glMapBufferRange", GL_ARRAY_BUFFER, 0, size, GL_MAP_READ_BIT));
      REQUIRE(bytes);
      CHECK(bytes[0] == 1);
      CHECK(bytes[size - 1] == last);
      REQUIRE(call("glUnmapBuffer", GL_ARRAY_BUFFER) == GL_TRUE);
    };
    check(0x5a);
    const Call partial{proc("glMapBufferRange"), {GL_ARRAY_BUFFER, 0, size / 2, GL_MAP_WRITE_BIT}, true};
    const Call finish{proc("glUnmapBuffer"), {GL_ARRAY_BUFFER}};
    replay<Word>(small ? "range" : "range16k", {partial, finish}, small ? 2000 : 160);
    check(0x5a);
    const Call replace{data, {GL_ARRAY_BUFFER, size, 0, GL_DYNAMIC_DRAW}};
    replay<Word>(small ? "orphan" : "orphan32k", {replace, map, unmap}, small ? 1500 : 120);
    check(0);
    const Call upload{data, {GL_ARRAY_BUFFER, size, source, GL_DYNAMIC_DRAW}};
    replay<Word>(small ? "upload" : "upload32k", {upload, map, unmap}, small ? 1500 : 120);
    check(0x5a);
  }
  // The indexed form must also retire CPU contents before GPU writes.
  auto buffers = gfx::current_gl_state()->buffers32;
  REQUIRE(buffers);
  REQUIRE(buffers->data.at(a).contents_known);
  CHECK_FALSE(buffers->data.at(a).gpu_writable);
  call("glBindBufferBase", GL_TRANSFORM_FEEDBACK_BUFFER, 0, a);
  REQUIRE(call("glGetError") == GL_NO_ERROR);
  CHECK(buffers->data.at(a).gpu_writable);
  CHECK_FALSE(buffers->data.at(a).contents_known);
  call("glBindBufferBase", GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0);
  CHECK_FALSE(buffers->data.at(b).gpu_writable);
  replay<Word>("writable", {{bind, {GL_PIXEL_PACK_BUFFER, a}}, {bind, {GL_PIXEL_PACK_BUFFER, b}}}, 10000);
  CHECK(buffers->data.at(b).gpu_writable);
  call("glDeleteBuffers", 2, names);
  // The two front-end paths consult mapped-buffer state before recording.
  // Keep actual shader execution minimal and avoid framebuffer readbacks.
  const auto program = call("glCreateProgram");
  REQUIRE(program);
  auto shader = [&](GLenum type, const char* text) {
    const auto object = call("glCreateShader", type);
    REQUIRE(object);
    GuestStorage string, table;
    const auto source = h2g(string.string(text));
    *g2h<Word>(table.resize(sizeof(Word))) = static_cast<Word>(source);
    call("glShaderSource", object, 1, table.address(), 0);
    call("glCompileShader", object);
    call("glGetShaderiv", object, GL_COMPILE_STATUS, names);
    REQUIRE(*g2h<GLint>(names) == GL_TRUE);
    call("glAttachShader", program, object);
    call("glDeleteShader", object);
  };
  shader(GL_VERTEX_SHADER, "#version 300 es\nuniform ivec2 bias;"
                           "void main(){gl_Position=vec4(vec2(bias),0.,1.);}");
  shader(GL_FRAGMENT_SHADER, "#version 300 es\nprecision mediump float; out vec4 color;"
                             "void main(){color=vec4(1.);}");
  call("glLinkProgram", program);
  call("glGetProgramiv", program, GL_LINK_STATUS, names);
  REQUIRE(*g2h<GLint>(names) == GL_TRUE);
  call("glUseProgram", program);
  GuestStorage label;
  const auto location = GLint(call("glGetUniformLocation", program, h2g(label.string("bias"))));
  REQUIRE(location >= 0);
  const auto slot = GuestAddr(location);
  replay<Word>("uniform2i", {{proc("glUniform2i"), {slot, 0, 0}},
                             {proc("glUniform2i"), {slot, 0xfffffffdu, 7}}}, 32768);
  call("glGetUniformiv", program, slot, names + 48);
  CHECK(g2h<GLint>(names + 48)[0] == -3);
  CHECK(g2h<GLint>(names + 48)[1] == 7);
  call("glUniform2i", slot, 0, 0);
  REQUIRE(call("glGetError") == GL_NO_ERROR);
  replay<Word>("mixed_state", {{proc("glEnable"), {GL_SCISSOR_TEST}},
                              {proc("glColorMask"), {1, 0, 1, 0}},
                              {proc("glViewport"), {0, 1, 12, 10}},
                              {proc("glScissor"), {1, 2, 10, 9}},
                              {proc("glUniform2i"), {slot, 1, 3}},
                              {proc("glDisable"), {GL_SCISSOR_TEST}},
                              {proc("glViewport"), {0, 0, 16, 16}},
                              {proc("glScissor"), {0, 0, 16, 16}},
                              {proc("glColorMask"), {1, 1, 1, 1}},
                              {proc("glUniform2i"), {slot, 0, 0}}}, 8192);
  REQUIRE(call("glIsEnabled", GL_SCISSOR_TEST) == GL_FALSE);
  call("glGetUniformiv", program, slot, names + 48);
  CHECK(g2h<GLint>(names + 48)[0] == 0);
  CHECK(g2h<GLint>(names + 48)[1] == 0);
  replay<Word>("draw", {{proc("glDrawArrays"), {GL_TRIANGLES, 0, 3}}}, 4096);
  replay<Word>("clear", {{proc("glClear"), {GL_COLOR_BUFFER_BIT}}}, 4096);
  // With a real emulated level in the share group, keep checking both
  // the default framebuffer and changes to the bound attachment.
  auto state = gfx::current_gl_state();
  if (state && state->astc_fallback) {
    call("glGenTextures", 1, names);
    const auto texture = *g2h<GLuint>(names);
    call("glBindTexture", GL_TEXTURE_2D, texture);
    call("glTexStorage2D", GL_TEXTURE_2D, 1, 0x93B0, 4, 4); // ASTC 4x4
    REQUIRE(call("glGetError") == GL_NO_ERROR);
    REQUIRE(!state->textures->levels.empty());
    replay<Word>("draw_tracked", {{proc("glDrawArrays"), {GL_TRIANGLES, 0, 3}}}, 4096);
    call("glGenFramebuffers", 1, names + 4);
    const auto framebuffer = *g2h<GLuint>(names + 4);
    call("glBindFramebuffer", GL_FRAMEBUFFER, framebuffer);
    call("glFramebufferTexture2D", GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    REQUIRE(call("glGetError") == GL_NO_ERROR);
    call("glClear", GL_COLOR_BUFFER_BIT);
    CHECK(call("glGetError") == GL_INVALID_FRAMEBUFFER_OPERATION);
    CHECK(state->framebuffer_cache.at(framebuffer));
    call("glDrawArrays", GL_TRIANGLES, 0, 3);
    CHECK(call("glGetError") == GL_INVALID_FRAMEBUFFER_OPERATION);
    call("glDrawElementsInstanced", GL_TRIANGLES, 0, GL_UNSIGNED_SHORT, 0, 1);
    CHECK(call("glGetError") == GL_INVALID_FRAMEBUFFER_OPERATION);
    call("glDrawRangeElements", GL_TRIANGLES, 0, 2, 0, GL_UNSIGNED_SHORT, 0);
    CHECK(call("glGetError") == GL_INVALID_FRAMEBUFFER_OPERATION);
    // Keep the emulated image on the read framebuffer. The draw
    // framebuffer uses an ordinary color attachment.
    call("glGenTextures", 1, names + 8);
    const auto color = *g2h<GLuint>(names + 8);
    call("glBindTexture", GL_TEXTURE_2D, color);
    call("glTexStorage2D", GL_TEXTURE_2D, 1, GL_RGBA8, 4, 4);
    call("glGenFramebuffers", 1, names + 12);
    const auto draw = *g2h<GLuint>(names + 12);
    call("glBindFramebuffer", GL_DRAW_FRAMEBUFFER, draw);
    call("glFramebufferTexture2D", GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    REQUIRE(call("glCheckFramebufferStatus", GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    REQUIRE(call("glGetError") == GL_NO_ERROR);
    replay<Word>("draw_fbo", {{proc("glDrawArrays"), {GL_TRIANGLES, 0, 3}}}, 4096);
    replay<Word>("clear_fbo", {{proc("glClear"), {GL_COLOR_BUFFER_BIT}}}, 4096);
    const auto bind_fbo = proc("glBindFramebuffer");
    replay<Word>("bind_fbo", {{bind_fbo, {GL_DRAW_FRAMEBUFFER, 0}},
                              {bind_fbo, {GL_DRAW_FRAMEBUFFER, draw}}}, 4096);
    call("glClear", GL_COLOR_BUFFER_BIT);
    CHECK(call("glGetError") == GL_NO_ERROR);
    call("glBindFramebuffer", GL_DRAW_FRAMEBUFFER, framebuffer);
    call("glClear", GL_COLOR_BUFFER_BIT);
    CHECK(call("glGetError") == GL_INVALID_FRAMEBUFFER_OPERATION);
    // A failed bind must not turn the cached rejection into an approval.
    call("glBindFramebuffer", GL_TEXTURE_2D, 0);
    CHECK(call("glGetError") == GL_INVALID_ENUM);
    call("glClear", GL_COLOR_BUFFER_BIT);
    CHECK(call("glGetError") == GL_INVALID_FRAMEBUFFER_OPERATION);
    call("glFramebufferTexture2D", GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    call("glClear", GL_COLOR_BUFFER_BIT);
    CHECK(call("glGetError") == GL_NO_ERROR);
    call("glFramebufferTexture2D", GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    call("glClear", GL_COLOR_BUFFER_BIT);
    CHECK(call("glGetError") == GL_INVALID_FRAMEBUFFER_OPERATION);
    // Deleting the currently bound object restores the default target.
    call("glDeleteFramebuffers", 1, names + 4);
    call("glClear", GL_COLOR_BUFFER_BIT);
    CHECK(call("glGetError") == GL_NO_ERROR);
    call("glDeleteFramebuffers", 1, names + 12);
    call("glDeleteTextures", 1, names + 8);
    call("glDeleteTextures", 1, names);
    texture_batch<Word>(*state, 0);
    texture_batch<Word>(*state, 256);
  }
  // Exercise signed counts, the fourth integer register and a nonzero
  // byte offset into an element buffer on both guest ABIs.
  call("glGenBuffers", 1, names);
  call("glBindBuffer", GL_ELEMENT_ARRAY_BUFFER, *g2h<GLuint>(names));
  const GLushort indices[]{0xffff, 0, 1, 2, 1, 2, 3};
  std::memcpy(g2h(names + 32), indices, sizeof(indices));
  call("glBufferData", GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), names + 32, GL_STATIC_DRAW);
  replay<Word>("draw_elements", {{proc("glDrawElements"), {GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 2}}}, 2048);
  replay<Word>("draw_instanced", {{proc("glDrawArraysInstanced"), {GL_TRIANGLES, 0, 3, 2}}}, 2048);
  const auto instanced = proc("glDrawElementsInstanced");
  replay<Word>("indexed_instanced", {{instanced, {GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 2, 2}}}, 4096, 5);
  replay<Word>("indexed_range", {{proc("glDrawRangeElements"),
                                  {GL_TRIANGLES, 0, 2, 3, GL_UNSIGNED_SHORT, 2}}}, 4096, 6);
  call("glGetIntegerv", GL_MINOR_VERSION, names + 16);
  if (*g2h<GLint>(names + 16) >= 2) {
    // Offset eight selects indices 1..3. A signed base of -1 restores 0..2.
    const auto base_vertex = proc("glDrawElementsBaseVertex");
    replay<Word>("indexed_base", {{base_vertex, {GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 8, 0xffffffffu}}}, 4096, 5);
    replay<Word>("indexed_instanced_base", {{proc("glDrawElementsInstancedBaseVertex"),
                                            {GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 8, 2, 0xffffffffu}}}, 4096, 6);
    replay<Word>("indexed_range_base", {{proc("glDrawRangeElementsBaseVertex"),
                                        {GL_TRIANGLES, 1, 3, 3, GL_UNSIGNED_SHORT, 8, 0xffffffffu}}}, 4096, 7);
    replay<Word>("indexed_batch", {{instanced, {GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 2, 2}},
                                   {base_vertex, {GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 8, 0xffffffffu}},
                                   {instanced, {GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 8, 1}},
                                   {base_vertex, {GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 2, 0}}}, 2048, 5);
  }
  call("glDrawElementsInstanced", GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 2, 0xffffffffu);
  CHECK(call("glGetError") == GL_INVALID_VALUE);
  call("glDrawRangeElements", GL_TRIANGLES, 2, 1, 3, GL_UNSIGNED_SHORT, 2);
  CHECK(call("glGetError") == GL_INVALID_VALUE);
  // Combine binds and state changes with draws so that ANGLE consumes
  // the new values. The shader keeps rasterization out of the measurement.
  call("glGenBuffers", 2, names + 8);
  const auto* streams = g2h<GLuint>(names + 8);
  REQUIRE(streams[0] != 0);
  REQUIRE(streams[1] != 0);
  replay<Word>("draw_batch", {{bind, {GL_ARRAY_BUFFER, streams[0]}},
                             {proc("glEnable"), {GL_SCISSOR_TEST}},
                             {proc("glViewport"), {0, 0, 8, 16}},
                             {proc("glScissor"), {0, 0, 8, 16}},
                             {proc("glUniform2i"), {slot, 1, 0}},
                             {proc("glDrawElements"), {GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 2}},
                             {bind, {GL_ARRAY_BUFFER, streams[1]}},
                             {proc("glViewport"), {8, 0, 8, 16}},
                             {proc("glScissor"), {8, 0, 8, 16}},
                             {proc("glUniform2i"), {slot, 0, 0}},
                             {proc("glDrawArraysInstanced"), {GL_TRIANGLES, 0, 3, 2}},
                             {proc("glDisable"), {GL_SCISSOR_TEST}}}, 1024);
  call("glGetIntegerv", GL_ARRAY_BUFFER_BINDING, names + 16);
  CHECK(*g2h<GLuint>(names + 16) == streams[1]);
  call("glGetIntegerv", GL_VIEWPORT, names + 16);
  CHECK(*g2h<GLint>(names + 16) == 8);
  CHECK(call("glIsEnabled", GL_SCISSOR_TEST) == GL_FALSE);
  call("glViewport", 0, 0, 16, 16);
  call("glScissor", 0, 0, 16, 16);
  call("glDeleteBuffers", 2, names + 8);
  REQUIRE(call("glGetError") == GL_NO_ERROR);
  call("glDrawArraysInstanced", GL_TRIANGLES, 0, 3, 0xffffffffu);
  CHECK(call("glGetError") == GL_INVALID_VALUE);
  call("glDrawElements", GL_TRIANGLES, 0xffffffffu, GL_UNSIGNED_SHORT, 2);
  CHECK(call("glGetError") == GL_INVALID_VALUE);
  call("glDeleteBuffers", 1, names);
  call("glUseProgram", 0);
  call("glDeleteProgram", program);
  CHECK(call("glGetError") == GL_NO_ERROR);
  egl_queries<Word>(context);
  egl_admission<Word>(context);
  REQUIRE(state);
  framebuffer_admission<Word>(*state);
}
}  // namespace

TEST_CASE("GLES buffer recording replay" * doctest::skip()) {
  if (!std::getenv("VENTURE_ANGLE_DIR")) {
    MESSAGE("Set VENTURE_ANGLE_DIR to run the GLES recording benchmark");
    return;
  }
  if (venture::process_config().isa() == venture::GuestIsa::a32) benchmark<std::uint32_t>();
  else benchmark<std::uint64_t>();

  // The dedicated CTest owns the host display. Let ANGLE join its Vulkan
  // cleanup thread before process exit tears down the validation layer.
  if (std::getenv("VENTURE_TEST_GLES_STANDALONE")) {
    CHECK(gfx::release_thread_for_os_quit());
    CHECK(gfx::terminate_for_os_quit());
  }
}
