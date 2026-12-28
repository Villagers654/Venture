// Guarded CRT calls with the guest address width and operation known at registration.
#pragma once

#include "common/environment.h"
#include "core/hle_runtime.h"
#include "hle/libc/libc_a.h"
#include "platform/memory.h"

namespace venture::hle::libc {
template<GuestIsa Isa, platform::NativeMemoryOp Op>
std::uint64_t memory_bound(void* d, const void* s, std::uint64_t n, int value = 0) {
  static_assert(Op != platform::NativeMemoryOp::find);
  if constexpr (Isa == GuestIsa::a32) {
    check_memory_range32(h2g(d), n, Op != platform::NativeMemoryOp::compare);
    if constexpr (Op != platform::NativeMemoryOp::fill) check_memory_range32(h2g(s), n, false);
  }
  platform::NativeMemoryFault fault;
  bool ok; int comparison = 0;
  if constexpr (Op == platform::NativeMemoryOp::copy) ok = platform::native_copy(h2g(d), h2g(s), n, fault);
  if constexpr (Op == platform::NativeMemoryOp::move) ok = platform::native_move(h2g(d), h2g(s), n, fault);
  if constexpr (Op == platform::NativeMemoryOp::fill) ok = platform::native_fill(h2g(d), value, n, fault);
  if constexpr (Op == platform::NativeMemoryOp::compare) ok = platform::native_compare(h2g(d), h2g(s), n, comparison, fault);
  if (!ok) throw MemoryFault{fault.address, fault.write, fault.bus};
  if constexpr (Op == platform::NativeMemoryOp::compare) return static_cast<std::uint64_t>(static_cast<std::int64_t>(comparison));
  else return h2g(d);
}

// Copy, move and fill return the guest destination already in r0. The ARM
// helpers return void. Only memcmp needs to replace the first register.
enum class Transfer32 { copy, move, compare, fill, aeabi_set, clear };
inline bool direct_transfers32() {
  return process_config().isa() == GuestIsa::a32 && !environment::getenv("VENTURE_TRACE_A32_HLE");
}
template<Transfer32 op> void transfer32(CallContext& ctx) {
  using Op = platform::NativeMemoryOp;
  const auto* regs = ctx.registers32();
  auto word = [&](int i) { return regs ? regs[i] : static_cast<std::uint32_t>(ctx.cpu().x(i)); };
  auto* d = g2h(word(0));
  const auto second = word(1);
  if constexpr (op == Transfer32::clear) {
    memory_bound<GuestIsa::a32, Op::fill>(d, nullptr, second);
  } else {
    const auto third = word(2);
    if constexpr (op == Transfer32::compare)
      ctx.return_x(static_cast<std::uint32_t>(memory_bound<GuestIsa::a32, Op::compare>(d, g2h(second), third)));
    if constexpr (op == Transfer32::fill)
      memory_bound<GuestIsa::a32, Op::fill>(d, nullptr, third, static_cast<int>(second));
    if constexpr (op == Transfer32::aeabi_set)
      memory_bound<GuestIsa::a32, Op::fill>(d, nullptr, second, static_cast<int>(third));
    if constexpr (op == Transfer32::copy || op == Transfer32::move)
      memory_bound<GuestIsa::a32, op == Transfer32::copy ? Op::copy : Op::move>(d, g2h(second), third);
  }
}
}  // namespace venture::hle::libc
