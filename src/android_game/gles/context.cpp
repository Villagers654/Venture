// SPDX-License-Identifier: GPL-3.0-or-later
// libventure_gles.so for games Venture installs on Android headsets: the
// game's GLES contexts without KHR_no_error, so the headset's OpenXR runtime
// can share them.
//
// A GLES session names the game's context (XrGraphicsBindingOpenGLESAndroidKHR)
// and the runtime makes its own context sharing with it, to reach the
// swapchain images. EGL lets a context share only with one made with the same
// no-error attribute (EGL_KHR_create_context_no_error: "If <share_context> was
// created with a different value of EGL_CONTEXT_OPENGL_NO_ERROR_KHR",
// EGL_BAD_MATCH). Quest games may ask for a no-error context (the driver's
// error checks off, for speed); Android XR's runtime makes its share context
// without it, so xrCreateSession fails ("Failed to create an egl client
// compositor", XR_ERROR_INITIALIZATION_FAILED) and the game hangs on its
// loading screen. Measured with The Walking Dead: Saints & Sinners (Unreal,
// GLES 3.2) on XREAL Aura (Android XR, Adreno): of seven contexts made to
// share with the game's, only the no-error one was created.
//
// PlatformInit loads this library before any of the game's own code, and it
// is global (-z global): the libraries the game loads afterwards bind
// eglCreateContext here first, and it calls libEGL's without the attribute. A
// no-error context only skips the driver's checks, so a game that makes no GL
// errors renders the same; Meta's runtime shares either kind.
#include <EGL/egl.h>
#include <android/log.h>
#include <dlfcn.h>

#include <cstdint>
#include <type_traits>
#include <vector>

#include "android_game/gles/no_error.h"

static_assert(std::is_same_v<EGLint, std::int32_t>);

namespace {
using CreateContext = EGLContext (*)(EGLDisplay, EGLConfig, EGLContext, const EGLint*);

// libEGL's own: a handle's lookup searches that library, never this one.
CreateContext egl_create_context() {
  static const CreateContext real = [] {
    void* egl = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    return egl ? reinterpret_cast<CreateContext>(dlsym(egl, "eglCreateContext")) : nullptr;
  }();
  return real;
}
}  // namespace

extern "C" __attribute__((visibility("default"))) EGLContext eglCreateContext(EGLDisplay display, EGLConfig config,
                                                                              EGLContext share,
                                                                              const EGLint* attribs) {
  const auto create = egl_create_context();
  if (!create) return EGL_NO_CONTEXT;
  std::vector<std::int32_t> kept;
  if (!venture::gles::without_no_error(attribs, kept)) return create(display, config, share, attribs);
  __android_log_print(ANDROID_LOG_INFO, "Venture",
                      "[gles] The game's context asked for no error checks; made with them, so the OpenXR runtime "
                      "can share it");
  return create(display, config, share, kept.data());
}
