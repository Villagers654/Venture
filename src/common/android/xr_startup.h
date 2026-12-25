// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <android/looper.h>
#include <jni.h>
#include <strings.h>
#include <sys/system_properties.h>

#include <exception>
#include <system_error>
#include <thread>

namespace venture::android::xr_startup {
// A NativeActivity can already have start, resume and window events
// queued when its native thread calls into PICO's OpenXR runtime.
inline bool pico_looper() {
  if (!ALooper_forThread()) return false;
  for (const char* key : {"ro.product.manufacturer", "ro.product.brand"}) {
    char value[PROP_VALUE_MAX]{};
    if (__system_property_get(key, value) >= 4 && strncasecmp(value, "pico", 4) == 0 &&
        (value[4] == '\0' || value[4] == ' ' || value[4] == '-' || value[4] == '_'))
      return true;
  }
  return false;
}

// The caller stays alive until initialization finishes. Only cross this
// boundary with a JavaVM and global JNI references, never the game's JNIEnv.
template <typename Start>
bool on_fresh_thread(JavaVM* vm, Start start) {
  bool completed = false;
  try {
    std::thread worker([&] {
      JNIEnv* env = nullptr;
      JavaVMAttachArgs args{JNI_VERSION_1_6, "Venture XR", nullptr};
      if (vm->AttachCurrentThread(&env, &args) != JNI_OK) return;
      try {
        start();
        completed = true;
      } catch (const std::exception&) {
        // Never let an exception escape the entry point of a native thread.
      }
      vm->DetachCurrentThread();
    });
    worker.join();
  } catch (const std::system_error&) {
    return false;
  }
  return completed;
}
}  // namespace venture::android::xr_startup
