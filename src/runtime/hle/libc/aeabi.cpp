// ARM RTABI32 4.3.4: all twelve helpers return void. memset takes (dest,n,c),
// unlike ISO C memset. The 4/8 suffix promises alignment, not a length multiple.
#include "hle/libc/memory_bound.h"

namespace venture::hle::libc {
namespace {
void copy(void* dest, const void* src, std::uint64_t n) {
  memory_bound<GuestIsa::a32, platform::NativeMemoryOp::copy>(dest, src, n);
}
void move(void* dest, const void* src, std::uint64_t n) {
  memory_bound<GuestIsa::a32, platform::NativeMemoryOp::move>(dest, src, n);
}
void set(void* dest, std::uint64_t n, int c) {
  memory_bound<GuestIsa::a32, platform::NativeMemoryOp::fill>(dest, nullptr, n, c);
}
void clear(void* dest, std::uint64_t n) {
  memory_bound<GuestIsa::a32, platform::NativeMemoryOp::fill>(dest, nullptr, n);
}
}
void register_aeabi(HleLibrary& lib) {
  if (process_config().isa() != GuestIsa::a32) return;
  const bool direct = direct_transfers32();
  for (const char* suffix : {"", "4", "8"}) {
    auto add = [&](std::string name, Handler normal, Handler fast) {
      name += suffix;
      if (direct) a32::register_adapter("libc.so", name, fast);
      libc::bind(lib, name, normal, Execution::InJit);
    };
    add("__aeabi_memcpy", wrap<&copy>(), transfer32<Transfer32::copy>);
    add("__aeabi_memmove", wrap<&move>(), transfer32<Transfer32::move>);
    add("__aeabi_memset", wrap<&set>(), transfer32<Transfer32::aeabi_set>);
    add("__aeabi_memclr", wrap<&clear>(), transfer32<Transfer32::clear>);
  }
}
}
