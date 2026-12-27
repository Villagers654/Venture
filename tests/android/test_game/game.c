// SPDX-License-Identifier: GPL-3.0-or-later
// A minimal Quest-style game for tools/android/headset_play_test.py. It is a
// NativeActivity whose APK ships stand-ins for XR and Platform loaders.
// Venture replaces them when it adapts the game. Exercise both early OpenXR
// layer discovery and the engine's explicit loader initialization. The game
// logs each step to logcat under VentureTestGame and finishes.
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <dlfcn.h>
#include <jni.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

#define XR_USE_PLATFORM_ANDROID
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#define TAG "VentureTestGame"
#define say(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

#if defined(__aarch64__)
#define GAME_ABI "arm64-v8a"
#elif defined(__arm__)
#define GAME_ABI "armeabi-v7a"
#else
#define GAME_ABI "other"
#endif

// VrApi_Types.h.
typedef struct {
  JavaVM* vm;
  JNIEnv* env;
  jobject activity;
} Java;
typedef struct {
  int32_t type, product, major, minor, patch, graphics_api;
  Java java;
} InitParms;

typedef int32_t (*PlatformInit)(const char*, jobject, JNIEnv*);
typedef int32_t (*VrapiInit)(const InitParms*);
typedef const char* (*VrapiVersion)(void);

void start_frames(ANativeActivity* activity, ANativeWindow* window);

// The native app's lifecycle commands are delivered on its looper. Queue
// one readable descriptor before VrApi startup and check it was not polled.
static int event_seen(int fd, int events, void* data) {
  (void)fd;
  (void)events;
  *(int*)data = 1;
  return 0;
}

static int initialize_vrapi(VrapiInit init, const InitParms* parms) {
  ALooper* looper = ALooper_forThread();
  int seen = 0;
  int fd = eventfd(1, EFD_CLOEXEC | EFD_NONBLOCK);
  int queued = looper && fd >= 0 &&
               ALooper_addFd(looper, fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, event_seen, &seen) == 1;
  int result = init(parms);
  if (queued && !seen) ALooper_removeFd(looper, fd);
  if (fd >= 0) close(fd);
  say("vrapi: startup event %s", !queued ? "unavailable" : seen ? "consumed" : "preserved");
  return result;
}

// Listing the game's own layers works even on an emulator with no runtime.
static int has_quest_layer(PFN_xrEnumerateApiLayerProperties enumerate) {
  XrApiLayerProperties layers[32] = {0};
  for (unsigned i = 0; i < 32; ++i) layers[i].type = XR_TYPE_API_LAYER_PROPERTIES;
  uint32_t count = 0;
  if (XR_FAILED(enumerate(32, &count, layers))) return 0;
  for (uint32_t i = 0; i < count; ++i)
    if (!strcmp(layers[i].layerName, "XR_APILAYER_VENTURE_quest_compat")) return 1;
  return 0;
}

static void check_loader(ANativeActivity* activity) {
  void* loader = dlopen("libopenxr_loader.so", RTLD_NOW);
  if (!loader) {
    say("openxr: not loaded: %s", dlerror());
    return;
  }
  PFN_xrEnumerateApiLayerProperties enumerate = dlsym(loader, "xrEnumerateApiLayerProperties");
  PFN_xrGetInstanceProcAddr get = dlsym(loader, "xrGetInstanceProcAddr");
  PFN_xrInitializeLoaderKHR initialize = NULL;
  if (get) get(XR_NULL_HANDLE, "xrInitializeLoaderKHR", (PFN_xrVoidFunction*)&initialize);
  if (!enumerate || !initialize) {
    say("openxr: missing loader entry points");
    return;
  }
  const int early = has_quest_layer(enumerate);
  XrLoaderInitInfoAndroidKHR info = {XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR, NULL, activity->vm, activity->clazz};
  const XrResult result = initialize((const XrLoaderInitInfoBaseHeaderKHR*)&info);
  say("openxr: layer before=%d init=%d after=%d", early, result, has_quest_layer(enumerate));
}

// Engines resolve Android expansions by the package name on the device.
// Check from the game's UID, including on emulators where adb cannot list it.
static int expansion(const char* folder, const char* kind) {
  const char* slash = folder ? strrchr(folder, '/') : NULL;
  if (!slash || !slash[1]) return 0;
  char path[1024];
  int count = snprintf(path, sizeof(path), "%s/%s.1.%s.obb", folder, kind, slash + 1);
  if (count < 0 || (size_t)count >= sizeof(path)) return 0;
  FILE* file = fopen(path, "rb");
  if (!file) return 0;
  char data[16] = {0};
  size_t size = fread(data, 1, sizeof(data), file);
  fclose(file);
  return size == strlen(kind) && !memcmp(data, kind, size);
}

static void run(ANativeActivity* activity) {
  JNIEnv* env = activity->env;
  say("start %s", GAME_ABI);
  say("expansions: main=%d patch=%d", expansion(activity->obbPath, "main"), expansion(activity->obbPath, "patch"));
  say("expansion assets: overflow1=%d overflow2=%d", expansion(activity->obbPath, "overflow1"),
      expansion(activity->obbPath, "overflow2"));

  void* platform = dlopen("libovrplatformloader.so", RTLD_NOW);
  if (!platform) {
    say("platform: not loaded: %s", dlerror());
  } else {
    PlatformInit init = (PlatformInit)dlsym(platform, "ovr_PlatformInitializeAndroid");
    say("platform: loaded, ovr_PlatformInitializeAndroid %s", init ? "found" : "missing");
    if (init) say("platform: ovr_PlatformInitializeAndroid returned %d", init("1234567890", activity->clazz, env));
  }

  check_loader(activity);
  void* vrapi = dlopen("libvrapi.so", RTLD_NOW);
  if (!vrapi) {
    say("vrapi: not loaded: %s", dlerror());
  } else {
    VrapiVersion version = (VrapiVersion)dlsym(vrapi, "vrapi_GetVersionString");
    VrapiInit init = (VrapiInit)dlsym(vrapi, "vrapi_Initialize");
    say("vrapi: loaded, version %s", version ? version() : "(none)");
    if (init) {
      // VRAPI_STRUCTURE_TYPE_INIT_PARMS, VrApi 1.1, OpenGL ES 3.
      InitParms parms = {1, 1, 1, 1, 0, 0x10300, {activity->vm, env, activity->clazz}};
      int result = initialize_vrapi(init, &parms);
      say("vrapi: vrapi_Initialize returned %d", result);
      if (result == 0) {
        activity->instance = vrapi;
        activity->callbacks->onNativeWindowCreated = start_frames;
        return;
      }
    }
  }
  say("done %s", GAME_ABI);
  ANativeActivity_finish(activity);
}

JNIEXPORT void ANativeActivity_onCreate(ANativeActivity* activity, void* saved, size_t size) {
  (void)saved;
  (void)size;
  run(activity);
}
