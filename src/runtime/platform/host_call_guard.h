#pragma once
#include <cstdint>
#include <string>
#include <type_traits>
namespace venture::platform {
// A hardware fault (access violation and the like) inside a guarded call.
// module is the faulting code's file name ("unknown" for an address no module
// holds, such as a call through a null pointer), offset its offset there.
struct HostCallFault {
  std::uint32_t code = 0;
  std::string module;
  std::uintptr_t offset = 0;
};
// Runs call(context). On Windows a hardware fault inside it ends the call and
// returns false with the fault filled in, instead of ending the process; other
// platforms just make the call. For calls into libraries Venture does not own
// (a VR runtime) at points where losing the library's state is survivable.
bool guarded_host_call(void (*call)(void*), void* context, HostCallFault& fault);
template<class F> bool guarded_host_call(F&& f, HostCallFault& fault) {
  using Callable = std::remove_reference_t<F>;
  return guarded_host_call([](void* context) { (*static_cast<Callable*>(context))(); },
                           const_cast<void*>(static_cast<const void*>(&f)), fault);
}
}  // namespace venture::platform
