#include "xr/host_teardown.h"
#include "common/log.h"
#include "platform/host_call_guard.h"
namespace venture::xr {
XrResult guarded_host_teardown(const char* call, const std::function<XrResult()>& teardown) {
  if (host_teardown_faulted()) return XR_ERROR_RUNTIME_FAILURE;
  XrResult result = XR_SUCCESS;
  platform::HostCallFault fault;
  if (platform::guarded_host_call([&] { result = teardown(); }, fault)) return result;
  note_host_teardown_fault();
  log::error("xr", "The VR runtime faulted inside {} (exception 0x{:08x} at {}+0x{:x}); Venture makes no further "
             "teardown calls into it", call, fault.code, fault.module, fault.offset);
  return XR_ERROR_RUNTIME_FAILURE;
}
}  // namespace venture::xr
