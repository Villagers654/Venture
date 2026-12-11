#include "android/errors.h"
#include "hle/libandroid/parts.h"
#include "android/native_window.h"
#include "android/framework_bridge.h"
#include <cmath>
#include <map>
#include <mutex>
namespace venture::hle::android_hle {
namespace {
using namespace venture::android;
NativeWindow* from_surface(void* env, _jobject* surface) {
  if (!surface) return nullptr;
  auto bridge = surface_bridge();
  if (bridge.from_surface) return bridge.from_surface(env, surface);
  log::warn("window", "ANativeWindow_fromSurface: framework surface bridge is not installed");
  fail(err::unsupported);
  return nullptr;
}
_jobject* to_surface(void* env, NativeWindow* window) {
  auto win = pin_native_window(h2g(window));
  if (!win) return nullptr;
  auto bridge = surface_bridge();
  if (bridge.to_surface) return bridge.to_surface(env, win.get());
  log::warn("window", "ANativeWindow_toSurface: framework surface bridge is not installed");
  return nullptr;
}
template <int Field>
int dimension(NativeWindow* p) {
  auto win = pin_native_window(h2g(p));
  if (!win) return -err::invalid;
  std::lock_guard lock(win->lock);
  return Field == 0 ? win->width : Field == 1 ? win->height : win->format;
}
int frame_rate(NativeWindow* p, float rate, std::int8_t compatibility) {
  auto win = pin_native_window(h2g(p));
  if (!win || !std::isfinite(rate) || rate < 0 || compatibility < 0 || compatibility > 1)
    return -err::invalid;
  std::lock_guard lock(win->lock);
  win->requested_frame_rate = rate;
  // Android treats this as a content-rate hint, not a promise to switch display modes.
  return 0;
}
// ASurfaceTexture (android/surface_texture_jni.h, API 28): an opaque handle to
// a global reference on the app's android.graphics.SurfaceTexture, whose calls
// go to that object as libandroid's do.
std::mutex surface_textures_mutex;
std::map<std::uint64_t, _jobject*> surface_textures;
std::uint64_t next_surface_texture = 0x5354000;
_jobject* surface_texture(std::uint64_t handle) {
  std::lock_guard lock(surface_textures_mutex);
  auto it = surface_textures.find(handle);
  return it == surface_textures.end() ? nullptr : it->second;
}
std::uint64_t texture_from(void* env, _jobject* object) {
  auto bridge = surface_bridge();
  if (!object || !bridge.surface_texture_ref) return 0;
  auto* ref = bridge.surface_texture_ref(env, object);
  if (!ref) return 0;
  std::lock_guard lock(surface_textures_mutex);
  next_surface_texture += 16;
  surface_textures[next_surface_texture] = ref;
  return next_surface_texture;
}
void texture_release(std::uint64_t handle) {
  _jobject* ref = nullptr;
  {
    std::lock_guard lock(surface_textures_mutex);
    auto it = surface_textures.find(handle);
    if (it == surface_textures.end()) return;
    ref = it->second;
    surface_textures.erase(it);
  }
  if (auto bridge = surface_bridge(); bridge.surface_texture_unref) bridge.surface_texture_unref(ref);
}
int texture_call(std::uint64_t handle, int op, int texture = 0, float* matrix = nullptr, std::int64_t* result = nullptr) {
  auto bridge = surface_bridge();
  auto* ref = surface_texture(handle);
  if (!ref || !bridge.surface_texture_call) return -err::invalid;
  return bridge.surface_texture_call(ref, op, texture, matrix, result);
}
NativeWindow* texture_window(std::uint64_t handle) {
  std::int64_t window = 0;
  return texture_call(handle, android::st_acquire_window, 0, nullptr, &window) == 0 && window ? g2h<NativeWindow>(GuestAddr(window)) : nullptr;
}
int texture_attach(std::uint64_t handle, std::uint32_t texture) { return texture_call(handle, android::st_attach, int(texture)); }
int texture_detach(std::uint64_t handle) { return texture_call(handle, android::st_detach); }
int texture_update(std::uint64_t handle) { return texture_call(handle, android::st_update); }
void texture_matrix(std::uint64_t handle, float* matrix) {
  if (matrix) texture_call(handle, android::st_matrix, 0, matrix);
}
std::int64_t texture_timestamp(std::uint64_t handle) {
  std::int64_t timestamp = 0;
  texture_call(handle, android::st_timestamp, 0, nullptr, &timestamp);
  return timestamp;
}
}  // namespace
void register_windows(HleLibrary& lib) {
  add<&from_surface>(lib, "ANativeWindow_fromSurface");
  add<&to_surface>(lib, "ANativeWindow_toSurface");
  add<&android::acquire>(lib, "ANativeWindow_acquire");
  add<&android::release>(lib, "ANativeWindow_release");
  add<&dimension<0>>(lib, "ANativeWindow_getWidth");
  add<&dimension<1>>(lib, "ANativeWindow_getHeight");
  add<&dimension<2>>(lib, "ANativeWindow_getFormat");
  add<&frame_rate>(lib, "ANativeWindow_setFrameRate");
  add<&android::set_window_geometry>(lib, "ANativeWindow_setBuffersGeometry");
  add<&android::lock_window>(lib, "ANativeWindow_lock");
  add<&texture_from>(lib, "ASurfaceTexture_fromSurfaceTexture");
  add<&texture_release>(lib, "ASurfaceTexture_release");
  add<&texture_window>(lib, "ASurfaceTexture_acquireANativeWindow");
  add<&texture_attach>(lib, "ASurfaceTexture_attachToGLContext");
  add<&texture_detach>(lib, "ASurfaceTexture_detachFromGLContext");
  add<&texture_update>(lib, "ASurfaceTexture_updateTexImage");
  add<&texture_matrix>(lib, "ASurfaceTexture_getTransformMatrix");
  add<&texture_timestamp>(lib, "ASurfaceTexture_getTimestamp");
  add<&android::unlock_window>(lib, "ANativeWindow_unlockAndPost");
}
}  // namespace venture::hle::android_hle
