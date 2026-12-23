// SPDX-License-Identifier: GPL-3.0-or-later
// Android apps must supply the VM and context before even enumerating
// layers. Initialize the bundled Khronos loader before the engine runs.
// The engine's own xrInitializeLoaderKHR and every xr* export are unchanged.
#include <jni.h>

#define XR_USE_PLATFORM_ANDROID
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

// The loader retains the context pointer for later runtime discovery.
// PlatformInit runs once on the main thread. Keep only the Application.
static jobject application;

JNIEXPORT jint JNICALL Java_org_venture_1emu_game_PlatformInit_nativeInitLoader(JNIEnv* env, jclass type,
                                                                              jobject context) {
  (void)type;
  if (application) return XR_SUCCESS;
  JavaVM* vm = NULL;
  if (!context || (*env)->GetJavaVM(env, &vm) != JNI_OK) return XR_ERROR_INITIALIZATION_FAILED;
  PFN_xrInitializeLoaderKHR initialize = NULL;
  XrResult result = xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", (PFN_xrVoidFunction*)&initialize);
  if (XR_FAILED(result)) return result;
  if (!initialize) return XR_ERROR_FUNCTION_UNSUPPORTED;
  jobject app = (*env)->NewGlobalRef(env, context);
  if (!app) return XR_ERROR_OUT_OF_MEMORY;
  XrLoaderInitInfoAndroidKHR info = {XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR, NULL, vm, app};
  result = initialize((const XrLoaderInitInfoBaseHeaderKHR*)&info);
  if (XR_SUCCEEDED(result))
    application = app;
  else
    (*env)->DeleteGlobalRef(env, app);
  return result;
}
