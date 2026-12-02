#pragma once

#include <cstdint>
#include <string>

#include "core/guest.h"

struct JNIEnv_;

namespace venture::java {
// Installed by libandroid before Java app launch. No ANativeActivity layout is
// duplicated here: libandroid owns it, its global activity reference,
// callbacks, guest VM/env, assets and paths. create runs
// ANativeActivity_onCreate on the calling Android main thread and returns its
// guest activity address. Null hooks produce UnsupportedOperationException,
// never a successful stub.
enum class NativeActivityEvent : std::int32_t {
  start = 1,
  resume,
  pause,
  stop,
  destroy,
  focus_gained,
  focus_lost,
  low_memory,
  surface_created,
  surface_changed,
  surface_destroyed,
  surface_redraw,
};
// An input event for a NativeActivity's input queue, as an Android device's
// input channel delivers it: a key (type 1) or a one-pointer motion (type 2)
// whose axes are indexed by Android axis number. Times are uptime nanoseconds.
struct NativeActivityInput {
  std::int32_t type = 1, device = 0, source = 0, action = 0, key_code = 0, scan_code = 0, meta_state = 0,
               repeat_count = 0, flags = 0;
  std::int64_t down_time = 0, event_time = 0;
  float axes[48]{};
};
struct NativeActivityBridge {
  GuestAddr (*create)(JNIEnv_* env, void* activity, const std::string& library,
                      const std::string& entry, std::string* error) = nullptr;
  // surface holds a borrowed NativeWindow guest pointer valid for the callback.
  // On destroy the implementation releases its owned state/global JNI refs.
  bool (*event)(GuestAddr activity, NativeActivityEvent event,
                GuestAddr surface, std::string* error) = nullptr;
  // Queues an event on the activity's input queue; false when it has none.
  bool (*input)(GuestAddr activity, const NativeActivityInput& event) = nullptr;
};
void set_native_activity_bridge(NativeActivityBridge bridge);
}  // namespace venture::java
