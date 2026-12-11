#include "hle/ovravatar/driver.h"
#include "common/log.h"
#include "core/a32_abi.h"
#include "core/hle.h"
#include "core/process.h"
#include "platform/memory.h"
#include <string>

namespace venture::hle::ovravatar {
namespace {
// The lookup answers every ovrAvatar_ function with one that returns zero, so no
// avatar specification, message or asset ever arrives and the game runs without
// avatars, as it does for a user who has none. The loader exits the game if any
// function is missing (First Steps).
void absent(CallContext& ctx) { ctx.return_x(0); }
void lookup(CallContext& ctx) {
  std::string name;
  // A 32-bit guest passes the name in r0's low word.
  const GuestAddr start = process_config().isa() == GuestIsa::a32 ? GuestAddr(std::uint32_t(ctx.x(0))) : ctx.x(0);
  for (GuestAddr p = start; p && name.size() < 128; ++p) {
    char c = 0;
    if (!platform::read_memory(p, &c, 1) || !c) break;
    name.push_back(c);
  }
  static const GuestAddr function = make_thunk("libovravatar.so", "<no avatar>", absent);
  ctx.return_x(name.starts_with("ovrAvatar") ? function : 0);
}
}  // namespace
GuestAddr driver_lookup() {
  static const GuestAddr address = [] {
    if (process_config().isa() == GuestIsa::a32) {
      a32::register_adapter("libovravatar.so", "<no avatar>", absent);
      a32::register_adapter("libovravatar.so", "<avatar driver lookup>", lookup);
    }
    log::info("avatar", "Avatar SDK 1 driver requested; the game runs without avatars");
    return make_thunk("libovravatar.so", "<avatar driver lookup>", lookup);
  }();
  return address;
}
}  // namespace venture::hle::ovravatar
