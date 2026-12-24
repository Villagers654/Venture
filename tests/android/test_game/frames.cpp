// SPDX-License-Identifier: GPL-3.0-or-later
// A small stereo workload for a real OpenXR headset. Use only the game's
// public VrApi exports, including the 32-bit layouts on armeabi-v7a.
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <android/native_activity.h>
#include <dlfcn.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <thread>
#include "hle/vrapi/abi32.h"

namespace {
namespace vr = venture::hle::vrapi;
#if defined(__LP64__)
namespace game = vr::abi;
#else
namespace game = vr::abi32;
#endif
using vr::abi::Mobile;
using vr::abi::TextureSwapChain;
#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "VentureTestGame", __VA_ARGS__)
#define CHECK(expr) do { if (!(expr)) { LOG("failed: %s", #expr); return false; } } while (0)
#define LOAD(name, type) auto name = reinterpret_cast<type>(dlsym(lib, "vrapi_" #name)); CHECK(name)

bool render(void *lib, const game::Mode &mode) {
  // Only the Android fixed-pose test runtime reads this. Check the image
  // the compositor receives as well as the slot the game drew into.
  setenv("VENTURE_MOCK_EYE_PIXELS", "1", 1);
  LOAD(EnterVrMode, Mobile *(*)(const game::Mode *));
  LOAD(LeaveVrMode, void (*)(Mobile *));
  LOAD(CreateTextureSwapChain3, TextureSwapChain *(*)(int, int64_t, int, int, int, int));
  LOAD(GetTextureSwapChainLength, int (*)(TextureSwapChain *));
  LOAD(GetTextureSwapChainHandle, GLuint (*)(TextureSwapChain *, int));
  LOAD(DestroyTextureSwapChain, void (*)(TextureSwapChain *));
  LOAD(WaitFrame, int (*)(Mobile *, uint64_t));
  LOAD(BeginFrame, int (*)(Mobile *, uint64_t));
  LOAD(GetPredictedDisplayTime, double (*)(Mobile *, int64_t));
  LOAD(GetPredictedTracking2, vr::abi::Tracking (*)(Mobile *, double));
  LOAD(SubmitFrame2, int (*)(Mobile *, const game::Submit *));
  auto *mobile = EnterVrMode(&mode);
  CHECK(mobile);
  LOG("entered VR on %s (%s)", glGetString(GL_RENDERER), glGetString(GL_VERSION));
  TextureSwapChain *chains[2];
  int lengths[2];
  game::Projection layer{};
  layer.header.type = 1;
  layer.header.color_scale = {1, 1, 1, 1};
  layer.header.src_blend = 1;
  for (int i = 0; i < 2; ++i) {
    chains[i] = CreateTextureSwapChain3(0, GL_RGBA8, 1440, 1440, 1, 3);
    CHECK(chains[i]);
    lengths[i] = GetTextureSwapChainLength(chains[i]);
    CHECK(lengths[i] == 3);
    auto &eye = layer.textures[i];
    eye.chain = reinterpret_cast<decltype(eye.chain)>(chains[i]);
    eye.rect = {0, 0, 1, 1};
    auto &m = eye.tan_angles.m;
    m[0][0] = m[1][1] = 0.5f;
    m[0][2] = m[1][2] = -0.5f;
    m[2][2] = -1;
  }
  GLuint fbo;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glDisable(GL_DITHER);
  const auto *header = &layer.header;
  using Clock = std::chrono::steady_clock;
  auto last = Clock::now();
  constexpr int warmup = 60, samples = 300;
  double intervals[samples];
  int tracked = 0;
  for (int frame = 1; frame <= warmup + samples; ++frame) {
    CHECK(WaitFrame(mobile, frame) == 0);
    CHECK(BeginFrame(mobile, frame) == 0);
    double time = GetPredictedDisplayTime(mobile, frame);
    CHECK(time > 0);
    auto tracking = GetPredictedTracking2(mobile, time);
    layer.head = tracking.head;
    if (frame > warmup && (tracking.status & 3) == 3) ++tracked;
    for (int i = 0; i < 2; ++i) {
      // Opposite slot orders during warmup. Submitting one eye image must
      // never overwrite another slot even if the runtime acquired that index.
      const bool probe = frame <= warmup;
      int slot = layer.textures[i].index = (frame - 1) * (probe && i ? 2 : 1) % lengths[i];
      GLuint id = GetTextureSwapChainHandle(chains[i], slot);
      CHECK(id);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, id, 0);
      CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
      if (probe && frame > 3) {
        GLubyte pixel[4]{};
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        CHECK(std::abs(int(pixel[0]) - (slot + 1) * 10) <= 1);
      }
      // A fixed-pose runtime capture can verify the frame number and eye
      // even when both SubmitFrame2 and xrEndFrame report success.
      if (probe)
        glClearColor(float((slot + 1) * 10) / 255.f, float(frame + 10) / 255.f, i ? 0.8f : 0.2f, 1);
      else
        glClearColor(0.04f, 0.12f, 0.18f, 1);
      glClear(GL_COLOR_BUFFER_BIT);
    }
    glFlush();
    CHECK(glGetError() == GL_NO_ERROR);
    game::Submit submit{0, 1, uint64_t(frame), time, 0, 1, {}};
    submit.layers = reinterpret_cast<decltype(submit.layers)>(&header);
    if (frame <= 12) {
      // The runtime copy must cover the entire image and restore our state.
      glEnable(GL_SCISSOR_TEST);
      glScissor(0, 0, 1, 1);
      glEnable(GL_RASTERIZER_DISCARD);
    }
    CHECK(SubmitFrame2(mobile, &submit) == 0);
    if (frame <= 12) {
      GLint read = 0, draw = 0;
      glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
      glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
      CHECK(GLuint(read) == fbo && GLuint(draw) == fbo);
      CHECK(glIsEnabled(GL_SCISSOR_TEST) && glIsEnabled(GL_RASTERIZER_DISCARD));
      glDisable(GL_SCISSOR_TEST);
      glDisable(GL_RASTERIZER_DISCARD);
      CHECK(glGetError() == GL_NO_ERROR);
    }
    auto now = Clock::now();
    if (frame > warmup) intervals[frame - warmup - 1] = std::chrono::duration<double, std::milli>(now - last).count();
    last = now;
  }
  std::sort(intervals, intervals + samples);
  LOG("stereo 1440x1440 samples=%d tracked=%d interval_ms p50=%.3f p95=%.3f p99=%.3f max=%.3f",
      samples, tracked, intervals[samples / 2 - 1], intervals[samples * 95 / 100 - 1],
      intervals[samples * 99 / 100 - 1], intervals[samples - 1]);
  glDeleteFramebuffers(1, &fbo);
  for (auto *chain : chains) DestroyTextureSwapChain(chain);
  LeaveVrMode(mobile);
  return tracked > 0;
}

bool session(ANativeActivity *app, ANativeWindow *window, JNIEnv *env, void *lib) {
  LOAD(Shutdown, void (*)());
  EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  CHECK(eglInitialize(display, nullptr, nullptr));
  EGLConfig config;
  EGLint count;
  const EGLint attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT | EGL_WINDOW_BIT,
                          EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
  CHECK(eglChooseConfig(display, attrs, &config, 1, &count) && count);
  const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
  const EGLint size[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
  EGLSurface surface = eglCreatePbufferSurface(display, config, size);
  CHECK(context && surface && eglMakeCurrent(display, surface, surface, context));
  game::Mode mode{2, 0x80000000u, {uintptr_t(app->vm), uintptr_t(env), uintptr_t(app->clazz)},
                  uintptr_t(display), uintptr_t(window), uintptr_t(context)};
  bool ok = render(lib, mode);
  Shutdown();
  eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroySurface(display, surface);
  eglDestroyContext(display, context);
  eglTerminate(display);
  return ok;
}
}  // namespace

extern "C" void start_frames(ANativeActivity *app, ANativeWindow *window) {
  app->callbacks->onNativeWindowCreated = nullptr;
  ANativeWindow_acquire(window);
  auto *worker = new std::thread([app, window, lib = app->instance] {
    JNIEnv *env = nullptr;
    bool ok = false;
    if (app->vm->AttachCurrentThread(&env, nullptr) == JNI_OK) {
      ok = session(app, window, env, lib);
      app->vm->DetachCurrentThread();
    }
    ANativeWindow_release(window);
    LOG("frames %s", ok ? "passed" : "failed");
    ANativeActivity_finish(app);
  });
  app->instance = worker;
  app->callbacks->onDestroy = [](ANativeActivity *activity) {
    auto *thread = static_cast<std::thread *>(activity->instance);
    thread->join();
    delete thread;
  };
}
