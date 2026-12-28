#pragma once
#include "core/hle.h"
#include "libc_parts.h"

namespace venture::hle::libc {
// A process uses one guest ABI. Bind the matching wire layouts once, alongside
// the normal handlers that run if a call would block or needs tracing.
struct ThreadFast {
  static bool decline(CallContext&) { return false; }
  TryHandler mutex_lock = decline, mutex_unlock = decline;
  TryHandler cond_signal = decline, cond_broadcast = decline;
  TryHandler rw_read = decline, rw_write = decline;
  TryHandler rw_tryread = decline, rw_trywrite = decline, rw_unlock = decline;
  TryHandler sem_post = decline, sem_wait = decline, sem_try = decline;
};
ThreadFast register_threads32_adapters(HleLibrary& lib);
}
