// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/address_space.h"
#include "platform/memory.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace venture::a64_code {
inline std::uint32_t rewrite(std::uint32_t insn) {
  // All rewritten instructions start with 0xd4 or 0xd5.
  if ((insn & 0xfe000000u) != 0xd4000000u) return insn;
  // CNTVCT has the same clock domain here as CNTPCT. This pin only decodes CNTPCT.
  if ((insn & ~31u) == 0xd53be040u) return (insn & 31u) | 0xd53be020u;
  // Arm's backwards-compatible HINT space includes PAC/AUT, BTI and XPACLRI.
  if ((insn & 0xfffff01fu) == 0xd503201fu) return 0xd503201fu;
  // Expose HLT through the same debugger stop as BRK (the backend only decodes BRK).
  if ((insn & 0xffe0001fu) == 0xd4400000u) return 0xd4200000u | (insn & 0x001fffe0u);
  // Privileged cache operations and forbidden ZVA become a precise undefined instruction.
  if ((insn & ~31u) == 0xd50b7420u || (insn & ~31u) == 0xd5087620u ||
      (insn & ~31u) == 0xd5087640u || (insn & ~31u) == 0xd5087a40u ||
      (insn & ~31u) == 0xd5087e40u || insn == 0xd508751fu || insn == 0xd508711fu) return 0;
  return insn;
}

// Portable block capture and install must see the same instruction words
// as translation. Batch within one guest page and retry each word on fault.
// A failed batch can leave a partial prefix, so overwrite the entire range.
inline void read_words(GuestAddr address, std::uint32_t* out, std::size_t count) {
  if (address & 3) {
    std::fill_n(out, count, 0u);
    return;
  }
  const auto& space = AddressSpace::get();
  while (count) {
    const auto left = (kGuestPageSize - (address & (kGuestPageSize - 1))) / 4;
    const auto n = std::min<std::size_t>(count, left);
    if (!space.is_guest_executable(address)) {
      std::fill_n(out, n, 0u);
    } else if (n >= 4 && platform::guarded_load_words(address, out, n)) {
      for (std::size_t i = 0; i < n; ++i) out[i] = rewrite(out[i]);
    } else {
      for (std::size_t i = 0; i < n; ++i) {
        std::uint32_t word;
        out[i] = platform::guarded_load32(address + 4 * i, word) ? rewrite(word) : 0;
      }
    }
    out += n;
    address += 4 * n;
    count -= n;
  }
}
}  // namespace venture::a64_code
