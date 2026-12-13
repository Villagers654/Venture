// SPDX-License-Identifier: GPL-3.0-or-later
// The shared Gear VR emulation emits touchpad and Back records. On Android
// their only destination is the game's own Activity, on its UI thread.
#include "android_game/vrapi/native.h"
#include "xr/gamepads.h"

namespace venture::xr::gamepads {
namespace {
void enqueue(JNIEnv *env, jobject activity, std::span<const std::int32_t> records) {
  // A native render thread's FindClass may see only the system loader.
  const auto owner = env->GetObjectClass(activity);
  if (!owner) return;
  const auto getter = env->GetMethodID(owner, "getClassLoader", "()Ljava/lang/ClassLoader;");
  if (!getter) return;
  const auto loader = env->CallObjectMethod(activity, getter);
  if (env->ExceptionCheck() || !loader) return;
  const auto cls = env->GetObjectClass(loader);
  if (!cls) return;
  const auto load = env->GetMethodID(cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
  if (!load) return;
  const auto name = env->NewStringUTF("org.venture_emu.game.LegacyInput");
  if (!name) return;
  const auto bridge = static_cast<jclass>(env->CallObjectMethod(loader, load, name));
  if (env->ExceptionCheck() || !bridge) return;
  const auto send = env->GetStaticMethodID(bridge, "post", "(Landroid/content/Context;[I)V");
  if (!send) return;
  const auto count = static_cast<jsize>(records.size());
  const auto values = env->NewIntArray(count);
  if (!values) return;
  env->SetIntArrayRegion(values, 0, count, records.data());
  if (!env->ExceptionCheck()) env->CallStaticVoidMethod(bridge, send, activity, values);
}
}  // namespace

void post(std::span<const std::int32_t> records) {
  if (records.empty()) return;
  auto *vm = vrapi_native::java_vm();
  auto activity = vrapi_native::activity();
  if (!vm || !activity) return;
  JNIEnv *env = nullptr;
  const auto status = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
  const bool attach = status == JNI_EDETACHED;
  if (attach && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
  if (!env || env->ExceptionCheck()) return;
  if (env->PushLocalFrame(12) == JNI_OK) {
    enqueue(env, activity, records);
    env->PopLocalFrame(nullptr);
  }
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (attach) vm->DetachCurrentThread();
}
}  // namespace venture::xr::gamepads
