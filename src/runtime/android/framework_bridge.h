#pragma once
#include "core/guest.h"
#include <cstdint>

// Compatible with JNI's forward declaration, without requiring host jni.h.
class _jobject;
namespace venture::android {
struct NativeWindow;
// One process-wide opaque AAssetManager for the package. The framework may call
// this directly from its AssetManager native. A null Java object returns 0.
GuestAddr asset_manager_from_java(_jobject* object);
GuestAddr package_asset_manager();

// Install once before running game code. env is the opaque GUEST JNIEnv*;
// implementations must obtain the host JNIEnv from java::host_env(), never
// dereference env as a host JNI table. from_surface returns an ACQUIRED window;
// to_surface returns a host JNI local reference for the calling thread.
// The framework must resolve JNI refs using JNI (never compare raw jobjects).
struct SurfaceBridge {
  NativeWindow* (*from_surface)(void* env, _jobject* surface) = nullptr;
  _jobject* (*to_surface)(void* env, NativeWindow* window) = nullptr;
  // AHardwareBuffer_fromHardwareBuffer (the object's buffer, not acquired) and
  // AHardwareBuffer_toHardwareBuffer (a new android.hardware.HardwareBuffer
  // holding its own reference).
  GuestAddr (*from_hardware_buffer)(void* env, _jobject* buffer) = nullptr;
  _jobject* (*to_hardware_buffer)(void* env, GuestAddr buffer) = nullptr;
  // ASurfaceTexture (android/surface_texture_jni.h) over the framework's
  // android.graphics.SurfaceTexture: a host global reference to the object
  // (nullptr if it is not one), its release, and one SurfaceTextureOp on it,
  // which returns 0 or a negative errno (a Java exception).
  _jobject* (*surface_texture_ref)(void* env, _jobject* texture) = nullptr;
  void (*surface_texture_unref)(_jobject* ref) = nullptr;
  int (*surface_texture_call)(_jobject* ref, int op, int texture, float* matrix, std::int64_t* result) = nullptr;
};
enum SurfaceTextureOp : int { st_acquire_window, st_attach, st_detach, st_update, st_matrix, st_timestamp };
void set_surface_bridge(SurfaceBridge bridge);
SurfaceBridge surface_bridge();
}  // namespace venture::android
