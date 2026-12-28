#pragma once
#include <cstdint>

namespace venture::platform::detail {
enum class Arm64MemoryAccess { unrelated, read, write };

constexpr Arm64MemoryAccess arm64_memory_access(std::uint64_t esr, std::uintptr_t pc,
    std::uintptr_t address, bool matches_read, bool matches_write) noexcept {
  using Access = Arm64MemoryAccess;
  if (!esr) {
    // Some Linux signal frames (including QEMU user mode) omit the ESR.
    // A fault at the PC may be an instruction fetch. Overlapping operands
    // cannot tell us which access to report to the guest either.
    if (pc == address || matches_read == matches_write) return Access::unrelated;
    return matches_write ? Access::write : Access::read;
  }
  // An explicit data abort's WnR bit is authoritative, even on overlap.
  const auto exception_class = (esr >> 26) & 0x3f;
  if (exception_class != 0x24 && exception_class != 0x25) return Access::unrelated;
  if (esr & (1u << 6)) return matches_write ? Access::write : Access::unrelated;
  return matches_read ? Access::read : Access::unrelated;
}
}
