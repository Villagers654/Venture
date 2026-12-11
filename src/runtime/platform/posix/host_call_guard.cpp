#include "platform/host_call_guard.h"
namespace venture::platform {
bool guarded_host_call(void (*call)(void*), void* context, HostCallFault&) {
  call(context);
  return true;
}
}  // namespace venture::platform
