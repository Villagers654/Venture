// SPDX-License-Identifier: GPL-3.0-or-later
// A small first-party OpenXR control, shared verbatim by both packages.
#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <jni.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include "scene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr auto stereo = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;

void require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

void check(XrResult result, const char* stage) {
  if (result != XR_SUCCESS) {
    if (result == XR_TIMEOUT_EXPIRED) throw std::runtime_error(std::string("OpenXR timed out at ") + stage + ".");
    std::string detail = result == XR_ERROR_RUNTIME_UNAVAILABLE ? "No OpenXR runtime available" : "OpenXR stopped";
    throw std::runtime_error(detail + " at " + stage + " (" + std::to_string(result) + ").");
  }
}

GLuint shader(GLenum type, const char* source) {
  GLuint id = glCreateShader(type);
  glShaderSource(id, 1, &source, nullptr);
  glCompileShader(id);
  GLint ok{};
  glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
  require(ok, "GLES could not compile the planet shader.");
  return id;
}

struct Eye {
  XrSwapchain chain{};
  XrExtent2Di size{};
  std::vector<XrSwapchainImageOpenGLESKHR> images;
};

struct Test {
  XrInstance instance{};
  XrSession session{};
  XrSpace space{};
  XrSystemId system{};
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLContext context = EGL_NO_CONTEXT;
  EGLSurface surface = EGL_NO_SURFACE;
  GLuint program{}, fbo{};
  Eye eyes[2];
  int frames{}, focused{};
  XrTime first{};
  bool running{};
  XrSessionState state = XR_SESSION_STATE_UNKNOWN;

  ~Test() {
    if (eglGetCurrentContext() != EGL_NO_CONTEXT && eglGetCurrentContext() == context) {
      glDeleteFramebuffers(1, &fbo);
      if (program) glDeleteProgram(program);
    }
    for (auto& eye : eyes)
      if (eye.chain) xrDestroySwapchain(eye.chain);
    if (space) xrDestroySpace(space);
    if (session) xrDestroySession(session);
    if (instance) xrDestroyInstance(instance);
    if (display != EGL_NO_DISPLAY) {
      eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
      if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
      eglTerminate(display);
    }
  }

  void start(JNIEnv* env, jobject application, jobject activity) {
    JavaVM* vm{};
    require(env->GetJavaVM(&vm) == JNI_OK, "Android VM unavailable.");
    PFN_xrVoidFunction address{};
    check(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", &address), "loader lookup");
    require(address, "Android OpenXR loader unavailable.");
    XrLoaderInitInfoAndroidKHR init{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR, nullptr, vm, application};
    check(reinterpret_cast<PFN_xrInitializeLoaderKHR>(address)(
              reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&init)), "loader initialization");
    XrInstanceCreateInfoAndroidKHR app{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR, nullptr, vm, activity};
    const char* extensions[]{XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME};
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO, &app};
    std::strcpy(info.applicationInfo.applicationName, "Orbit Check");
    info.applicationInfo.applicationVersion = 1;
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    info.enabledExtensionCount = 2;
    info.enabledExtensionNames = extensions;
    check(xrCreateInstance(&info, &instance), "instance creation");
    XrSystemGetInfo hmd{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    check(xrGetSystem(instance, &hmd, &system), "headset selection");
    check(xrGetInstanceProcAddr(instance, "xrGetOpenGLESGraphicsRequirementsKHR", &address), "GLES lookup");
    require(address, "OpenXR GLES support unavailable.");
    XrGraphicsRequirementsOpenGLESKHR limits{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    check(reinterpret_cast<PFN_xrGetOpenGLESGraphicsRequirementsKHR>(address)(instance, system, &limits),
          "GLES requirements");
    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    require(display != EGL_NO_DISPLAY && eglInitialize(display, nullptr, nullptr), "EGL initialization failed.");
    const EGLint attributes[]{EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                              EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig config{};
    EGLint count{};
    require(eglChooseConfig(display, attributes, &config, 1, &count) && count == 1, "No suitable GLES config.");
    const EGLint pbuffer[]{EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    const EGLint gles[]{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    surface = eglCreatePbufferSurface(display, config, pbuffer);
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, gles);
    require(context != EGL_NO_CONTEXT && surface != EGL_NO_SURFACE && eglMakeCurrent(display, surface, surface, context),
            "Could not create a GLES 3 context.");
    GLint major{}, minor{};
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    require(XR_MAKE_VERSION(major, minor, 0) >= limits.minApiVersionSupported, "GLES is below the runtime minimum.");
    XrGraphicsBindingOpenGLESAndroidKHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, display,
                                              config, context};
    XrSessionCreateInfo create{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, system};
    check(xrCreateSession(instance, &create, &session), "session creation");
    XrReferenceSpaceCreateInfo ref{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_VIEW};
    ref.poseInReferenceSpace.orientation.w = 1.f;
    check(xrCreateReferenceSpace(session, &ref, &space), "view space");

    uint32_t n{};
    check(xrEnumerateSwapchainFormats(session, 0, &n, nullptr), "format count");
    std::vector<int64_t> formats(n);
    check(xrEnumerateSwapchainFormats(session, n, &n, formats.data()), "formats");
    int64_t fmt = std::ranges::find(formats, GL_SRGB8_ALPHA8) != formats.end() ? GL_SRGB8_ALPHA8 : GL_RGBA8;
    require(std::ranges::find(formats, fmt) != formats.end(), "No compatible color format.");
    XrViewConfigurationView views[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    check(xrEnumerateViewConfigurationViews(instance, system, stereo, 2, &n, views), "stereo configuration");
    require(n == 2, "Two views are required.");
    for (int i = 0; i < 2; ++i) {
      auto& eye = eyes[i];
      XrSwapchainCreateInfo swap{XR_TYPE_SWAPCHAIN_CREATE_INFO};
      swap.format = fmt;
      swap.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
      swap.sampleCount = swap.arraySize = swap.faceCount = swap.mipCount = 1;
      swap.width = std::min(views[i].recommendedImageRectWidth, 1280u);
      swap.height = std::min(views[i].recommendedImageRectHeight, 1280u);
      eye.size = {int(swap.width), int(swap.height)};
      check(xrCreateSwapchain(session, &swap, &eye.chain), "color swapchain");
      check(xrEnumerateSwapchainImages(eye.chain, 0, &n, nullptr), "image count");
      eye.images.resize(n, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
      check(xrEnumerateSwapchainImages(eye.chain, n, &n,
            reinterpret_cast<XrSwapchainImageBaseHeader*>(eye.images.data())), "swapchain images");
    }

    program = glCreateProgram();
    GLuint vertex = shader(GL_VERTEX_SHADER, orbit::vertex), fragment = shader(GL_FRAGMENT_SHADER, orbit::fragment);
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint linked{};
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    require(linked, "GLES could not link the planet shader.");
    glGenFramebuffers(1, &fbo);
  }

  void draw(Eye& eye, const XrView& view, float seconds) {
    XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    uint32_t index{};
    check(xrAcquireSwapchainImage(eye.chain, &acquire, &index), "image acquisition");
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, 2000000000};
    check(xrWaitSwapchainImage(eye.chain, &wait), "image wait");
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, eye.images.at(index).image, 0);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "Eye framebuffer incomplete.");
    glViewport(0, 0, eye.size.width, eye.size.height);
    glUseProgram(program);
    const auto& f = view.fov;
    const auto& q = view.pose.orientation;
    const auto& p = view.pose.position;
    glUniform4f(glGetUniformLocation(program, "tangents"), std::tan(f.angleLeft), std::tan(f.angleDown),
                std::tan(f.angleRight), std::tan(f.angleUp));
    glUniform4f(glGetUniformLocation(program, "orientation"), q.x, q.y, q.z, q.w);
    glUniform3f(glGetUniformLocation(program, "eye"), p.x, p.y, p.z);
    glUniform1f(glGetUniformLocation(program, "time"), seconds);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glFlush();
    require(glGetError() == GL_NO_ERROR, "GLES reported a drawing error.");
    XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    check(xrReleaseSwapchainImage(eye.chain, &release), "image release");
  }

  void frame() {
    XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState prediction{XR_TYPE_FRAME_STATE};
    check(xrWaitFrame(session, &wait, &prediction), "frame wait");
    XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
    // A discarded previous frame still leaves this one ready for submission.
    if (auto result = xrBeginFrame(session, &begin); result != XR_FRAME_DISCARDED) check(result, "frame start");
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, prediction.predictedDisplayTime, XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
    XrCompositionLayerProjectionView projected[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                                  {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 0, space, 2, projected};
    auto header = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer);
    if (prediction.shouldRender) {
      XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO, nullptr, stereo, prediction.predictedDisplayTime, space};
      XrViewState tracking{XR_TYPE_VIEW_STATE};
      XrView views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
      uint32_t n{};
      check(xrLocateViews(session, &locate, &tracking, 2, &n, views), "eye poses");
      constexpr auto valid = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
      if (n == 2 && (tracking.viewStateFlags & valid) == valid) {
        if (!first) first = prediction.predictedDisplayTime;
        for (int i = 0; i < 2; ++i) {
          draw(eyes[i], views[i], float(prediction.predictedDisplayTime - first) * 1e-9f);
          projected[i].pose = views[i].pose;
          projected[i].fov = views[i].fov;
          projected[i].subImage = {eyes[i].chain, {{0, 0}, eyes[i].size}, 0};
        }
        end.layerCount = 1;
        end.layers = &header;
      }
    }
    check(xrEndFrame(session, &end), "frame submission");
    if (end.layerCount) {
      ++frames;
      if (state == XR_SESSION_STATE_FOCUSED) ++focused;
    }
  }

  std::string loop(JNIEnv* env, jobject activity) {
    auto stopped = env->GetFieldID(env->GetObjectClass(activity), "stopped", "Z");
    require(stopped, "Cannot observe Android activity state.");
    auto deadline = Clock::now() + 17s;
    auto finish = Clock::time_point::max();
    bool exiting = false;
    while (Clock::now() < deadline) {
      if (env->GetBooleanField(activity, stopped)) return "Activity paused before the test finished.";
      XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
      XrResult poll = xrPollEvent(instance, &buffer);
      if (poll != XR_EVENT_UNAVAILABLE) {
        check(poll, "event polling");
        if (buffer.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) return "OpenXR runtime lost.";
        if (buffer.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) continue;
        state = reinterpret_cast<XrEventDataSessionStateChanged*>(&buffer)->state;
        if (state == XR_SESSION_STATE_READY) {
          XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, stereo};
          check(xrBeginSession(session, &begin), "session start");
          running = true;
        } else if (state == XR_SESSION_STATE_STOPPING) {
          check(xrEndSession(session), "session end");
          running = false;
          return exiting ? "OpenXR session completed." : "The runtime stopped the session early.";
        } else if (state == XR_SESSION_STATE_EXITING || state == XR_SESSION_STATE_LOSS_PENDING) {
          return "OpenXR session closed early.";
        }
        continue;
      }
      if (!running) {
        std::this_thread::sleep_for(10ms);
        continue;
      }
      frame();
      if (focused == 1 && finish == Clock::time_point::max()) {
        finish = Clock::now() + 7s;
        deadline = finish + 1s;
      }
      if (!exiting && Clock::now() >= finish && focused > 1) {
        check(xrRequestExitSession(session), "session exit");
        exiting = true;
        deadline = Clock::now() + 2s;
      }
    }
    if (exiting) return "OpenXR timed out while closing the session.";
    if (!running) return "OpenXR did not make the session ready.";
    if (!frames) return "No renderable stereo views arrived.";
    return focused ? "OpenXR stopped submitting focused frames." : "OpenXR never gave the test focus.";
  }
};
}  // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_org_venture_1emu_orbit_OrbitActivity_runStereo(JNIEnv* env, jobject activity, jobject context) {
  // The loader owns one instance. A timed-out driver call must not race a retry.
  static std::mutex lock;
  std::unique_lock guard(lock, std::try_to_lock);
  if (!guard.owns_lock()) return env->NewStringUTF("Previous OpenXR session is still closing.");
  // The loader retains the application context across launches. The runtime
  // can use the current activity on other threads until xrDestroyInstance.
  static jobject application{};
  if (!application) application = env->NewGlobalRef(context);
  if (!application) return nullptr;
  struct ActivityRef {
    JNIEnv* env;
    jobject ref;
    ~ActivityRef() { if (ref) env->DeleteGlobalRef(ref); }
  } current{env, env->NewGlobalRef(activity)};
  if (!current.ref) return nullptr;
  Test test;
  std::string result;
  try {
    test.start(env, application, current.ref);
    auto ready = env->GetMethodID(env->GetObjectClass(activity), "rendererReady", "()V");
    if (!ready) return nullptr;
    env->CallVoidMethod(activity, ready);
    if (env->ExceptionCheck()) return nullptr;
    result = test.loop(env, activity);
  } catch (const std::exception& error) {
    result = error.what();
  }
  if (env->ExceptionCheck()) return nullptr;
  result += "\nStereo frames submitted: " + std::to_string(test.frames) +
            "\nWhile focused: " + std::to_string(test.focused);
  return env->NewStringUTF(result.c_str());
}
