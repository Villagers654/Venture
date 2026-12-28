// SPDX-License-Identifier: GPL-3.0-or-later
// Every SBFM, UBFM and BFM encoding (32- and 64-bit, all immr/imms) and every valid
// 64-bit AND, ORR and EOR (immediate) against the architecture's DecodeBitMasks/ROR model,
// over edge and patterned inputs. The JIT translates the bitfield moves as
// shift-and-mask (LSL, LSR, ASR, UBFX, SBFX, UBFIZ, SBFIZ, UXT*, SXT*) and
// emits low-word AND masks as 32-bit operations, so each form is checked with
// the source register both overwritten and kept live for a second use.
// Word zero-extensions (UXTW, FP loads, FMOV from W) of 32-bit loads and W
// reads run with dirty upper register and vector bits.
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/profiling.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace Dynarmic;

std::uint64_t address(const void* p) { return reinterpret_cast<std::uintptr_t>(p); }

std::uint64_t ones(unsigned n) { return n >= 64 ? ~std::uint64_t(0) : (std::uint64_t(1) << n) - 1; }
std::uint64_t ror(std::uint64_t x, unsigned r, unsigned size) {
  r %= size;
  x &= ones(size);
  return r ? ((x >> r) | (x << (size - r))) & ones(size) : x;
}
std::uint64_t replicate(std::uint64_t element, unsigned esize, unsigned size) {
  std::uint64_t result = 0;
  for (unsigned i = 0; i < size; i += esize) result |= element << i;
  return result;
}

struct Masks { std::uint64_t wmask, tmask; };
// DecodeBitMasks from the Arm ARM.
std::optional<Masks> decode_bit_masks(unsigned n, unsigned imms, unsigned immr, bool immediate, unsigned size) {
  const unsigned combined = n << 6 | (~imms & 0x3f);
  if (!combined) return std::nullopt;
  const unsigned len = 31 - std::countl_zero(combined);
  if (len < 1) return std::nullopt;
  const unsigned levels = unsigned(ones(len));
  if (immediate && (imms & levels) == levels) return std::nullopt;
  const unsigned s = imms & levels, r = immr & levels;
  const unsigned esize = 1u << len;
  const unsigned d = (s - r) & (esize - 1);
  const std::uint64_t welem = ones(s + 1), telem = ones(d + 1);
  return Masks{replicate(ror(welem, r, esize), esize, size), replicate(telem, esize, size)};
}

// SBFM (signed) / UBFM from the Arm ARM; results are register-width, W zero-extended.
std::uint64_t bitfield(bool sign, unsigned size, unsigned immr, unsigned imms, std::uint64_t src) {
  const auto m = *decode_bit_masks(size == 64, imms, immr, false, size);
  const std::uint64_t bot = ror(src, immr, size) & m.wmask;
  if (!sign) return bot & m.tmask;
  const std::uint64_t top = (src >> imms) & 1 ? ones(size) : 0;
  return ((top & ~m.tmask) | (bot & m.tmask)) & ones(size);
}

// BFM from the Arm ARM: the destination keeps the bits outside the field.
std::uint64_t bitfield_insert(unsigned size, unsigned immr, unsigned imms, std::uint64_t dst, std::uint64_t src) {
  const auto m = *decode_bit_masks(size == 64, imms, immr, false, size);
  const std::uint64_t bot = (dst & ~m.wmask) | (ror(src, immr, size) & m.wmask);
  return ((dst & ~m.tmask) | (bot & m.tmask)) & ones(size);
}

class Cpu final : private A64::UserCallbacks {
 public:
  explicit Cpu(bool register_cache, bool packed = false, bool baseline_features = false, bool eliminate_get_set = true) {
    A64::UserConfig c;
    c.callbacks = this;
    c.enable_cycle_counting = false;
    c.check_halt_on_memory_access = true;
    c.fastmem_pointer = 0; c.fastmem_address_space_bits = 64; c.silently_mirror_fastmem = false;
    c.enable_register_cache = register_cache;
    if (baseline_features) c.disabled_host_features = ~std::uint32_t(0);
    if (!eliminate_get_set) c.optimizations = all_safe_optimizations & ~OptimizationFlag::GetSetElimination;
    if (packed) {
      c.enable_bounded_halt_polling = c.nzcv_exit_liveness = true;
      c.cold_code_region = c.compact_block_links = c.adjacent_block_links = true;
      c.block_alignment = 1;
    }
    jit = std::make_unique<A64::Jit>(c);
  }
  void load(std::initializer_list<std::uint32_t> words) {
    // Give each program a stable address instead of flushing every translated
    // block. Cache invalidation has dedicated tests; this matrix checks opcodes.
    auto& block = code.emplace_back();
    block.fill(0xd4000001);  // svc #0
    std::copy(words.begin(), words.end(), block.begin());
  }
  void run(std::uint64_t x0, std::uint64_t x6 = 0x5a5a5a5a00000006, unsigned iterations = 0, std::uint64_t pc = 0) {
    jit->ClearHalt(HaltReason::UserDefined1);
    for (std::size_t i = 0; i < 8; ++i) jit->SetRegister(i, 0x5a5a5a5a00000000 | i);
    for (std::size_t i = 0; i < 4; ++i) jit->SetVector(i, {~std::uint64_t(0), ~std::uint64_t(0)});
    jit->SetRegister(0, x0);
    jit->SetRegister(6, x6);
    jit->SetRegister(8, x0);
    if (iterations) {
      jit->SetRegister(4, 0);
      jit->SetRegister(5, iterations);
    }
    jit->SetPC(pc ? pc : address(code.back().data()));
    jit->Run();
  }
  std::unique_ptr<A64::Jit> jit;

 private:
  std::deque<std::array<std::uint32_t, 8>> code;
  std::optional<std::uint32_t> MemoryReadCode(std::uint64_t p) override {
    std::uint32_t word; std::memcpy(&word, reinterpret_cast<void*>(p), sizeof(word)); return word;
  }
  std::uint64_t MemoryRead(std::uint64_t, std::size_t) override { throw std::runtime_error("unexpected read"); }
  void MemoryWrite(std::uint64_t, std::uint64_t, std::size_t) override { throw std::runtime_error("unexpected write"); }
  A64::Vector MemoryRead128(std::uint64_t) override { throw std::runtime_error("unexpected read128"); }
  void MemoryWrite128(std::uint64_t, A64::Vector) override { throw std::runtime_error("unexpected write128"); }
  std::uint64_t MemoryAtomic(std::uint64_t, std::size_t, A64::AtomicOp, std::uint64_t, std::uint64_t) override { throw std::runtime_error("unexpected atomic"); }
  A64::Vector MemoryAtomicCompareAndSwap128(std::uint64_t, A64::Vector, A64::Vector) override { throw std::runtime_error("unexpected CASP"); }
  void CallSVC(std::uint32_t) override { jit->HaltExecution(HaltReason::UserDefined1); }
  void ExceptionRaised(std::uint64_t, A64::Exception) override { throw std::runtime_error("unexpected exception"); }
  void AddTicks(std::uint64_t) override {}
  std::uint64_t GetTicksRemaining() override { return 1000000; }
  std::uint64_t GetCNTPCT() override { return 0; }
};

void require(bool ok, const std::string& what) { if (!ok) throw std::runtime_error(what); }
std::string hex(std::uint64_t v) { char b[24]; std::snprintf(b, sizeof(b), "%#llx", static_cast<unsigned long long>(v)); return b; }

using u32 = std::uint32_t;
using u64 = std::uint64_t;

// ANDS/BICS clear both C and V. The sign follows the operation width,
// even if the immediate fits in the low word of a 64-bit operand.
u32 flags(u64 result, unsigned width) {
  return result == 0 ? 0x40000000u : result >> (width - 1) ? 0x80000000u : 0;
}

bool holds(unsigned cond, u32 nzcv) {
  const bool n = nzcv >> 31, z = nzcv >> 30 & 1;
  const bool conditions[]{z, false, n, false, false, !n, !n && !z};
  return conditions[cond / 2] != bool(cond & 1);
}

void logical_checks(const std::array<u64, 10>& inputs) {
  constexpr u32 svc = 0xd4000001;
  constexpr u32 operations[]{
      0xf240011f, 0xf2401d1f, 0xf261011f, 0xf241011f, 0x72001d1f, 0x7201011f, // TST immediate
      0xf261811f, 0xf2407d02, 0xf2610102, 0x72010102, 0x72001d02, 0xf2401d02, // sign-extended, low-word and byte masks
      0xea06011f, 0x6a06011f, 0xea060102, 0x6a060102, 0xea260102, 0x6a260102, // TST, ANDS, BICS
      0xea060108, 0x6a260108, 0xea08011f, 0x6a08011f, // in place and aliased operands
      0x6ae60d02, 0xea06151f}; // BICS W2,W8,W6,ROR #3 and TST X8,X6,LSL #5
  unsigned cases = 0;
  for (bool cache : {false, true}) for (bool baseline : {false, true}) {
    Cpu cpu(cache, cache, baseline);
    for (u32 op : operations) for (unsigned cond = 0; cond < 14; ++cond) for (bool clobber : {false, true}) {
      // CSET X3,cond consumes host flags. EOR X7,X0,X6 clobbers them.
      // B.cond must work in both cases. Each exit reads NZCV via MRS.
      const u32 second = clobber ? 0xca060007 : 0x9a9f07e3 | (cond ^ 1) << 12;
      cpu.load({op, second, 0x54000060 | cond, 0xd53b4204, svc, 0xd53b4205, svc});
      const unsigned width = op >> 31 ? 64 : 32;
      for (auto x : inputs) for (auto y : inputs) {
        u64 operand = y;
        if (op & 0x10000000) {
          operand = decode_bit_masks(op >> 22 & 1, op >> 10 & 63, op >> 16 & 63, true, width)->wmask;
        } else {
          if ((op >> 16 & 31) == 8) operand = x;
          if (op == 0x6ae60d02) operand = ror(y, 3, width);
          if (op == 0xea06151f) operand = y << 5;
          if (op & 0x00200000) operand = ~operand;
        }
        const u64 value = x & operand & ones(width);
        const u32 nzcv = flags(value, width);
        const bool pass = holds(cond, nzcv);
        cpu.jit->SetPstate(0xf0000000);
        cpu.run(x, y);
        require(cpu.jit->GetPstate() == nzcv && cpu.jit->GetRegister(pass ? 5 : 4) == nzcv, "flags " + hex(op));
        if (clobber) require(cpu.jit->GetRegister(7) == (x ^ y), "EOR " + hex(op));
        else require(cpu.jit->GetRegister(3) == pass, "CSET " + hex(op));
        require(cpu.jit->GetRegister(2) == ((op & 31) == 2 ? value : 0x5a5a5a5a00000002ull), "result " + hex(op));
        require(cpu.jit->GetRegister(8) == ((op & 31) == 8 ? value : x) && cpu.jit->GetRegister(6) == y, "operands " + hex(op));
        ++cases;
      }
    }
  }
  std::printf("jit_logical_flags: %u cases passed\n", cases);
}

// Single-use inputs. Try both aliases as destinations, other pinned
// registers and an ordinary state store. A read must leave all 64 bits
// intact unless the guest explicitly writes the register.
void word_input_checks(const std::array<u64, 10>& inputs) {
  unsigned cases = 0;
  for (bool cache : {true, false}) for (bool baseline : {true, false}) {
    Cpu cpu(cache, true, baseline);
    const auto check = [&](u32 opcode, auto model) {
      for (unsigned d : {0u, 2u, 8u, 9u, 10u, 20u, 30u}) {
        cpu.load({opcode | d});
        for (auto x : inputs) for (auto y : inputs) {
          cpu.jit->SetRegister(9, y);
          cpu.run(x);
          const u64 result = u32(model(u32(x), u32(y)));
          if (cpu.jit->GetRegister(d) != result || cpu.jit->GetRegister(8) != (d == 8 ? result : x) ||
              cpu.jit->GetRegister(9) != (d == 9 ? result : y))
            throw std::runtime_error("word operand op=" + hex(opcode | d) + " x=" + hex(x) + " y=" + hex(y));
          ++cases;
        }
      }
    };
    check(0x0b090100, [](u32 x, u32 y) { return x + y; });
    check(0x0b090900, [](u32 x, u32 y) { return x + (y << 2); });
    check(0x4b090100, [](u32 x, u32 y) { return x - y; });
    check(0x1b097d00, [](u32 x, u32 y) { return x * y; });
    check(0x0a090100, [](u32 x, u32 y) { return x & y; });
    check(0x0a290100, [](u32 x, u32 y) { return x & ~y; });
    check(0x2a090100, [](u32 x, u32 y) { return x | y; });
    check(0x4a090100, [](u32 x, u32 y) { return x ^ y; });
    check(0x1ac90900, [](u32 x, u32 y) { return y ? x / y : 0; });
    check(0x1ac90d00, [](u32 x, u32 y) { return y ? std::int64_t(std::int32_t(x)) / std::int32_t(y) : 0; });
    check(0x13883520, [](u32 x, u32 y) { return ((u64(y) << 32) | x) >> 13; });
    for (bool cmp : {true, false}) {
      cpu.load({cmp ? 0x6b09011fu : 0x6a09011fu}); // cmp or tst w8,w9
      for (auto x : inputs) for (auto y : inputs) {
        cpu.jit->SetRegister(9, y);
        cpu.run(x);
        const u32 a = u32(x), b = u32(y), diff = a - b;
        const u32 carry = a >= b ? 0x20000000u : 0;
        const u32 overflow = ((a ^ b) & (a ^ diff) & 0x80000000u) >> 3;
        require(cpu.jit->GetPstate() == (cmp ? flags(diff, 32) | carry | overflow : flags(a & b, 32)), "word input flags");
        require(cpu.jit->GetRegister(8) == x && cpu.jit->GetRegister(9) == y, "flag operands");
        ++cases;
      }
    }
  }
  for (bool baseline : {true, false}) for (bool eliminate : {true, false}) {
    Cpu cpu(true, true, baseline, eliminate);
    // X3 keeps the old value of X8 live across a word update. Also
    // exercise two operands that refer to the same physical register.
    for (u32 op : {0x0b090108u, 0x0b080108u, 0x0a280108u}) {
      cpu.load({0xaa0803e3, op, 0x8b080064, 0x8b090105});
      for (u64 x : inputs) for (u64 y : inputs) {
        cpu.jit->SetRegister(9, y);
        cpu.run(x);
        const u64 result = op == 0x0b090108 ? u32(x + y) : op == 0x0b080108 ? u32(x + x) : 0;
        require(cpu.jit->GetRegister(3) == x && cpu.jit->GetRegister(4) == x + result && cpu.jit->GetRegister(5) == result + y &&
                cpu.jit->GetRegister(8) == result && cpu.jit->GetRegister(9) == y, "old word alias");
        ++cases;
      }
    }
  }
  std::printf("word operand checks=%u\n", cases);
}

void reused_word_checks(const std::array<u64, 10>& inputs) {
  unsigned cases = 0;
  for (bool cache : {true, false}) for (bool baseline : {true, false}) for (bool eliminate : {true, false}) {
    Cpu cpu(cache, true, baseline, eliminate);
    // Multiple uses, including repeated operands, a folded shift, flags
    // and a last use overwriting one source. X8 must survive intact.
    cpu.load({0x0b090100, 0x4a090101, 0x0b090122, // add w0,w8,w9 / eor w1,w8,w9 / add w2,w9,w9
              0x0b080923, 0x6b090104, 0x1b087d06, 0x4a080129}); // add (lsl 2), subs, mul w6,w8,w8, eor w9
    for (u64 x : inputs) for (u64 y : inputs) {
      const u32 a = u32(x), b = u32(y), diff = a - b;
      const u32 carry = a >= b ? 0x20000000u : 0;
      const u32 overflow = ((a ^ b) & (a ^ diff) & 0x80000000u) >> 3;
      cpu.jit->SetRegister(9, y);
      cpu.run(x);
      require(cpu.jit->GetRegister(0) == a + b && cpu.jit->GetRegister(1) == (a ^ b) &&
              cpu.jit->GetRegister(2) == b + b && cpu.jit->GetRegister(3) == b + (a << 2) &&
              cpu.jit->GetRegister(4) == diff && cpu.jit->GetRegister(6) == a * a &&
              cpu.jit->GetRegister(8) == x && cpu.jit->GetRegister(9) == (a ^ b) &&
              cpu.jit->GetPstate() == (flags(diff, 32) | carry | overflow), "reused word operands");
      ++cases;
    }

    // A widening user, FP transfer or SetW must retain zero extension,
    // even when other consumers only need the low word.
    cpu.load({0x0b090100, 0x4a090101, 0x1e270123, 0x2a0903e4, 0x8b294125, 0xd3407d22});
    for (u64 x : inputs) for (u64 y : inputs) {
      const u32 a = u32(x), b = u32(y);
      cpu.jit->SetRegister(9, y);
      cpu.run(x);
      require(cpu.jit->GetRegister(0) == a + b && cpu.jit->GetRegister(1) == (a ^ b) &&
              cpu.jit->GetRegister(2) == b && cpu.jit->GetVector(3) == A64::Vector{b, 0} &&
              cpu.jit->GetRegister(4) == b && cpu.jit->GetRegister(5) == y + b &&
              cpu.jit->GetRegister(8) == x && cpu.jit->GetRegister(9) == y, "mixed word consumers");
      ++cases;
    }
  }
  std::printf("reused word checks=%u\n", cases);
}

u32 reverse_bytes(u32 x) {
  return (x << 24) | ((x & 0xff00) << 8) | ((x >> 8) & 0xff00) | (x >> 24);
}

// Leave the full X8 source live, overwrite either input or write a separate
// cached or uncached register. Both UXTW and FMOV consume the word in-block.
void word_checks(const std::array<u64, 10>& inputs) {
  unsigned cases = 0;
  for (bool cache : {true, false}) for (bool baseline : {true, false}) {
    Cpu cpu(cache, true, baseline);
    const auto check = [&](u32 opcode, auto model, std::optional<u32> immediate = {}) {
      for (u32 d : {2u, 6u, 8u, 9u}) {
        cpu.load({0xaa0003e8, 0xaa0603e7, // mov x8,x0 and mov x7,x6
                  immediate ? 0x52800006 | (*immediate << 5) : 0xd503201f,
                  opcode | d, 0x8b204023 | (d << 16), 0x1e270002 | (d << 5), 0xaa0803e4});
        for (u64 x : inputs) for (u64 y : {0ull, 1ull, 0xffffffffull, 0x1234567800000020ull, 0xdeadbeef0000003full}) {
          const u64 operand = immediate ? *immediate : y;
          const u64 result = u32(model(u32(x), u32(operand)));
          cpu.run(x, y);
          if (cpu.jit->GetRegister(d) != result || cpu.jit->GetRegister(3) != 0x5a5a5a5a00000001ull + result ||
              cpu.jit->GetVector(2) != A64::Vector{result, 0} || cpu.jit->GetRegister(4) != (d == 8 ? result : x) ||
              cpu.jit->GetRegister(6) != (d == 6 ? result : operand) || cpu.jit->GetRegister(7) != y)
            throw std::runtime_error("word result op=" + hex(opcode | d) + " x=" + hex(x) + " y=" + hex(operand));
          ++cases;
        }
      }
    };
    check(0x2a2803e0, [](u32 x, u32) { return ~x; });
    check(0x5ac00900, [](u32 x, u32) { return reverse_bytes(x); });
    check(0x5ac01100, [](u32 x, u32) { return std::countl_zero(x); });
    check(0x13001d00, [](u32 x, u32) { return std::int8_t(x); });
    check(0x13003d00, [](u32 x, u32) { return std::int16_t(x); });
    check(0x1ac60900, [](u32 x, u32 y) { return y ? x / y : 0; });
    check(0x1ac60d00, [](u32 x, u32 y) { return y ? std::int64_t(std::int32_t(x)) / std::int32_t(y) : 0; });
    for (unsigned s = 0; s < 32; ++s) {
      check(0x53007d00 | (s << 16), [s](u32 x, u32) { return x >> s; });
      check(0x13007d00 | (s << 16), [s](u32 x, u32) { return std::int32_t(x) >> s; });
      check(0x13880100 | (s << 10), [s](u32 x, u32) { return std::rotr(x, int(s)); });
      check(0x138800c0 | (s << 10), [s](u32 x, u32 y) { return ((u64(y) << 32) | x) >> s; });
    }
    // Variable shifts, and constant propagation through W6, including counts
    // that x64 masks to zero. Disable BMI2 above to cover the CL fallback.
    for (const auto amount : std::array<std::optional<u32>, 8>{std::nullopt, 0u, 1u, 31u, 32u, 33u, 64u, 255u}) {
      check(0x1ac62100, [](u32 x, u32 y) { return x << (y & 31); }, amount);
      check(0x1ac62500, [](u32 x, u32 y) { return x >> (y & 31); }, amount);
      check(0x1ac62900, [](u32 x, u32 y) { return std::int32_t(x) >> (y & 31); }, amount);
      check(0x1ac62d00, [](u32 x, u32 y) { return std::rotr(x, int(y & 31)); }, amount);
    }
  }
  std::printf("word checks=%u\n", cases);
}

#if defined(__x86_64__) || defined(_M_X64)
std::size_t word_bytes = 0;
void count_word_bytes(const void* begin, const void* end, std::string_view name) {
  if (name.starts_with("a64_"))
    word_bytes += static_cast<const std::uint8_t*>(end) - static_cast<const std::uint8_t*>(begin);
}

std::size_t word_input_benchmark(unsigned blocks, bool cache, bool reuse = false) {
  constexpr u64 seed = 0xabcdef01973b13f1ull, add = 0x5aa55aa58123abcdull;
  constexpr u64 mask = 0xa5a5a5a5fff01234ull, sub = 0xfedefede3210ffffull;
  u32 x8 = u32(seed), x0 = u32(seed), x1 = 1;
  std::vector<u32> words;
  for (unsigned i = 0; i < blocks; ++i) {
    // add w8,w8,w9 / eor w0,w0,w10 / sub w1,w1,w20
    words.insert(words.end(), {0x0b090108, 0x4a0a0000, 0x4b140021});
    x8 += u32(add);
    x0 ^= u32(mask);
    x1 -= u32(sub);
    if (reuse) {
      // Reuse all three inputs after the other operations.
      // eor w8,w8,w10 / sub w0,w0,w20 / add w1,w1,w9
      words.insert(words.end(), {0x4a0a0108, 0x4b140000, 0x0b090021});
      x8 ^= u32(mask);
      x0 -= u32(sub);
      x1 += u32(add);
    }
    words.insert(words.end(), {i + 1 < blocks ? 0x14000002u : 0xd4000001u, 0xd503201f});
  }
  Cpu cpu(cache, true);
  cpu.jit->SetRegister(9, add);
  cpu.jit->SetRegister(10, mask);
  cpu.jit->SetRegister(20, sub);
  const auto run = [&] { cpu.run(seed, 0, 0, address(words.data())); };
  const auto check = [&] {
    require(cpu.jit->GetRegister(8) == x8 && cpu.jit->GetRegister(0) == x0 &&
            cpu.jit->GetRegister(1) == x1, "input benchmark outputs");
    require(cpu.jit->GetRegister(9) == add && cpu.jit->GetRegister(10) == mask && cpu.jit->GetRegister(20) == sub, "input benchmark sources");
  };
  word_bytes = 0;
  SetCodeRegistrationCallback(count_word_bytes);
  const auto start = std::chrono::steady_clock::now();
  run();
  const auto cold = std::chrono::steady_clock::now() - start;
  SetCodeRegistrationCallback(nullptr);
  require(word_bytes != 0, "missing operand code");
  check();
  constexpr unsigned total = 1 << 20;
  const auto begin = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < total / blocks; ++i) run();
  const auto elapsed = std::chrono::steady_clock::now() - begin;
  check();
  const char* name = reuse ? "reuse" : cache ? "inputs" : "uncached";
  std::printf("WORD case=%s_%u bytes=%zu ns=%.3f cold_ns=%.3f\n", name, blocks, word_bytes,
              std::chrono::duration<double, std::nano>(elapsed).count() / total,
              std::chrono::duration<double, std::nano>(cold).count() / blocks);
  return word_bytes;
}

// SHR and SHL use the same instruction lengths for nonzero immediate
// counts. Compare the same stores with the register cache and BMI2 off.
std::size_t shift_bytes(bool right) {
  std::array<u32, 13> words{};
  for (unsigned i = 0; i < 12; ++i) {
    const unsigned s = i + 3;
    words[i] = (right ? 0x53007d00 | (s << 16) : 0x53000100 | ((32 - s) << 16) | ((31 - s) << 10)) | (i + 12);
  }
  words.back() = 0xd4000001;
  Cpu cpu(false, true, true);
  constexpr u64 input = 0xfedcba9876543210ull;
  word_bytes = 0;
  SetCodeRegistrationCallback(count_word_bytes);
  cpu.run(input, 0, 0, address(words.data()));
  SetCodeRegistrationCallback(nullptr);
  for (unsigned i = 0; i < 12; ++i) {
    const auto expected = right ? u32(input) >> (i + 3) : u32(input) << (i + 3);
    require(cpu.jit->GetRegister(i + 12) == expected, "shift result");
  }
  return word_bytes;
}

// Five independent outputs per block. X8 advances each time. Separately
// exercise the state stores, pinned registers and an unchanged ALU control.
void word_benchmark(const char* name, unsigned blocks, bool pinned, bool control) {
  constexpr u64 start = 0xa5a5a5a5a123abcdull, step = 0x12345678bde71321ull;
  constexpr u32 y = u32(step);
  const auto out = pinned ? std::array{0u, 1u, 9u, 10u, 20u} : std::array{2u, 3u, 4u, 7u, 11u};
  std::vector<u32> words;
  u32 x = u32(start);
  std::array<u32, 5> expected{};
  for (unsigned i = 0; i < blocks; ++i) {
    const unsigned s = i % 31 + 1;
    const auto ops = control ? std::array<u32, 5>{0x0b060100, 0x4b060100, 0x0a060100, 0x2a060100, 0x4a060100}
                             : std::array<u32, 5>{0x5ac00900, 0x5ac01100, 0x13007d00 | (s << 16),
                                                  0x13880100 | (s << 10), 0x138800c0 | (s << 10)};
    expected = control ? std::array<u32, 5>{x + y, x - y, x & y, x | y, x ^ y}
                       : std::array<u32, 5>{reverse_bytes(x), u32(std::countl_zero(x)), u32(std::int32_t(x) >> s),
                                            std::rotr(x, int(s)), u32(((u64(y) << 32) | x) >> s)};
    for (unsigned j = 0; j < ops.size(); ++j) words.push_back(ops[j] | out[j]);
    words.push_back(0x0b060108); // add w8,w8,w6
    words.push_back(i + 1 < blocks ? 0x14000002 : 0xd4000001); // branch over padding or halt
    words.push_back(0xd503201f);
    x += y;
  }
  Cpu cpu(true, true);
  const auto run = [&] { cpu.run(start, step, 0, address(words.data())); };
  const auto check = [&] {
    for (unsigned j = 0; j < out.size(); ++j)
      require(cpu.jit->GetRegister(out[j]) == expected[j], "word benchmark output");
    require(cpu.jit->GetRegister(8) == x && cpu.jit->GetRegister(6) == step, "word benchmark inputs");
  };
  word_bytes = 0;
  SetCodeRegistrationCallback(count_word_bytes);
  run();
  SetCodeRegistrationCallback(nullptr);
  require(word_bytes != 0, "missing word code");
  check();
  constexpr unsigned total = 1 << 20;
  const auto begin = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < total / blocks; ++i) run();
  const auto elapsed = std::chrono::steady_clock::now() - begin;
  check();
  std::printf("WORD case=%s_%u bytes=%zu ns=%.3f\n", name, blocks, word_bytes,
              std::chrono::duration<double, std::nano>(elapsed).count() / total);
}
#endif

void logical_benchmarks() {
  constexpr unsigned n = 125000;
  std::vector<u64> words(n);
  Cpu cpu(true, true);
  struct Case { const char* name; u32 op; u64 mask; bool select = false, mixed = false; };
  for (Case s : {Case{"tst_bit", 0xf240011f, 1}, Case{"tst_high", 0xf241011f, 1ull << 63},
                 Case{"tst_reg", 0xea06011f, 1}, Case{"ands", 0xea060102, 1}, Case{"bics", 0xea260102, ~1ull},
                 Case{"tst_select", 0xf240011f, 1, true}, Case{"reg_select", 0xea06011f, 1, true},
                 Case{"mixed_bit", 0xf240011f, 1, false, true}, Case{"mixed_reg", 0xea06011f, 1, false, true},
                 Case{"mixed_high", 0xf241011f, 1ull << 63, false, true}, Case{"mixed_ands", 0xea060102, 1, false, true},
                 Case{"mixed_bics", 0xea260102, ~1ull, false, true}, Case{"mixed_select", 0xea06011f, 1, true, true},
                 Case{"control", 0xd503201f, 1}, Case{"mixed_control", 0xd503201f, 1, false, true}}) {
    const bool control = s.op == 0xd503201f;
    unsigned expected = 0;
    u32 seed = 42;
    for (unsigned i = 0; i < n; ++i) {
      seed = 1664525u * seed + 1013904223u;
      const bool set = s.mixed ? seed >> 31 : i % 5 == 0;
      words[i] = set ? 0x8000000000000001ull : 0;
      expected += set;
    }
    std::array<double, 24> samples{};
    for (auto& ns : samples) {
      // Load a flag word, use B.EQ (control TBZ) or CSET NE to count matches.
      cpu.load({0xf8408408, s.op, s.select ? 0x9a9f07e2u : control ? 0x36000048u : 0x54000040u,
                s.select ? 0x8b020084u : 0x91000484u, 0xd10004a5, 0xb5ffff65, 0xd4000001});
      cpu.run(address(words.data()), s.mask, 256);
      const auto start = std::chrono::steady_clock::now();
      cpu.run(address(words.data()), s.mask, n);
      ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / n;
      require(cpu.jit->GetRegister(4) == expected && cpu.jit->GetRegister(5) == 0, "flag scan count");
      if (!control) require(cpu.jit->GetPstate() == flags(words.back() & (s.op == 0xea260102 ? ~s.mask : s.mask), 64), "flag scan NZCV");
    }
    std::sort(samples.begin(), samples.end());
    const double ns = (samples[samples.size() / 2] + samples[samples.size() / 2 - 1]) / 2;
    std::printf("logical case=%s iterations=%u layouts=%zu ns=%.3f\n", s.name, n, samples.size(), ns);
  }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    // Each cache mode is an independent exhaustive matrix; no arguments runs both.
    const std::string mode = argc == 2 ? argv[1] : "all";
    require(argc <= 2 && (mode == "all" || mode == "cache" || mode == "uncached" || mode == "flags" || mode == "words"),
            "usage: jit_bitfield_test [cache|uncached|flags|words]");
    constexpr std::array<std::uint64_t, 10> inputs{
        0, 1, 0xffffffffffffffff, 0x8000000000000000, 0x7fffffffffffffff, 0x0000000080000000,
        0x00000000ffffffff, 0x0123456789abcdef, 0xfedcba9876543210, 0xa5a5a5a5c3c3c3c3};
    if (mode == "words") {
      word_checks(inputs);
      word_input_checks(inputs);
      reused_word_checks(inputs);
#if defined(__x86_64__) || defined(_M_X64)
      const auto left = shift_bytes(false), right = shift_bytes(true);
      std::printf("word shifts left=%zu right=%zu\n", left, right);
      // Allow a different exit encoding but catch a two-byte MOV per store.
      require(left && right && right <= left + 12, "redundant right shift extensions");
      for (unsigned blocks : {64u, 2048u, 16384u}) {
        word_benchmark("stores", blocks, false, false);
        word_benchmark("pinned", blocks, true, false);
        word_benchmark("control", blocks, false, true);
        const auto pinned = word_input_benchmark(blocks, true);
        const auto uncached = word_input_benchmark(blocks, false);
        const auto reused = word_input_benchmark(blocks, true, true);
        // Bound redundant register traffic without tying the test to
        // an exact byte count or to the host's execution speed.
        if (blocks >= 2048) {
          require(pinned * 2 < uncached, "word operand code size");
          // Twice as many operations with three shared inputs. Leave
          // room for the intermediate results and alternate encodings.
          require(reused * 2 < pinned * 5, "reused operand code size");
        }
      }
#endif
      return 0;
    }
    if (mode == "flags") {
      logical_checks(inputs);
      logical_benchmarks();
      return 0;
    }
    constexpr std::uint32_t svc = 0xd4000001;
    unsigned cases = 0;
    for (const bool cache : {true, false}) {
      if ((mode == "cache" && !cache) || (mode == "uncached" && cache)) continue;
      Cpu cpu(cache);
      for (const unsigned size : {32u, 64u}) {
        const std::uint32_t sf = size == 64 ? 1u : 0u;
        for (const bool sign : {true, false}) {
          for (unsigned immr = 0; immr < size; ++immr) for (unsigned imms = 0; imms < size; ++imms) {
            const std::uint32_t op = sf << 31 | (sign ? 0u : 2u) << 29 | 0x26u << 23 | sf << 22 | immr << 16 | imms << 10;
            const std::string name = std::string(sign ? "SBFM" : "UBFM") + (size == 64 ? " x" : " w") +
                                     " immr=" + std::to_string(immr) + " imms=" + std::to_string(imms);
            // xbfm x2, x0; xbfm x0, x0 (in place); orr x3, xzr, x8 (x0's original stays in x8); svc.
            cpu.load({op | 0u << 5 | 2u, op | 0u << 5 | 0u, 0xaa0803e3u, svc});
            for (const auto x : inputs) {
              cpu.run(x);
              const auto expected = bitfield(sign, size, immr, imms, x & ones(size));
              require(cpu.jit->GetRegister(2) == expected, name + " x=" + hex(x) + " got " + hex(cpu.jit->GetRegister(2)) + " want " + hex(expected));
              require(cpu.jit->GetRegister(0) == expected, name + " in place x=" + hex(x));
              require(cpu.jit->GetRegister(3) == x, name + " source copy x=" + hex(x));
              ++cases;
            }
            // Live source: xbfm x2, x0; add x4, x0, x2; svc.
            cpu.load({op | 0u << 5 | 2u, 0x8b020004u, svc, svc});
            for (const auto x : inputs) {
              cpu.run(x);
              const auto expected = bitfield(sign, size, immr, imms, x & ones(size));
              require(cpu.jit->GetRegister(4) == x + expected, name + " live source x=" + hex(x));
              ++cases;
            }
          }
        }
      }
      // BFM (BFI, BFXIL) into a fresh destination, in place, into a varied destination, source live.
      for (const unsigned size : {32u, 64u}) {
        const std::uint32_t sf = size == 64 ? 1u : 0u;
        for (unsigned immr = 0; immr < size; ++immr) for (unsigned imms = 0; imms < size; ++imms) {
          const std::uint32_t op = sf << 31 | 1u << 29 | 0x26u << 23 | sf << 22 | immr << 16 | imms << 10;
          const std::string name = std::string("BFM") + (size == 64 ? " x" : " w") +
                                   " immr=" + std::to_string(immr) + " imms=" + std::to_string(imms);
          // bfm x2, x0; bfm x5, x5; bfm x6, x0; add x4, x0, x2; svc.
          cpu.load({op | 0u << 5 | 2u, op | 5u << 5 | 5u, op | 0u << 5 | 6u, 0x8b020004u, svc});
          for (const auto x : inputs) {
            cpu.run(x, ~x);
            const auto reg2 = bitfield_insert(size, immr, imms, 0x5a5a5a5a00000002 & ones(size), x & ones(size));
            const auto reg5 = bitfield_insert(size, immr, imms, 0x5a5a5a5a00000005 & ones(size), 0x5a5a5a5a00000005 & ones(size));
            const auto reg6 = bitfield_insert(size, immr, imms, ~x & ones(size), x & ones(size));
            require(cpu.jit->GetRegister(2) == reg2, name + " x=" + hex(x) + " got " + hex(cpu.jit->GetRegister(2)) + " want " + hex(reg2));
            require(cpu.jit->GetRegister(5) == reg5, name + " in place");
            require(cpu.jit->GetRegister(6) == reg6, name + " varied destination x=" + hex(x));
            require(cpu.jit->GetRegister(4) == x + reg2, name + " live source x=" + hex(x));
            ++cases;
          }
        }
      }
      // AND, ORR and EOR x2, x0, #imm and in place for every valid 64-bit logical immediate
      // (single-bit and wide low masks are BTR/BTS/BTC and shift pairs).
      for (const std::uint32_t opc : {0u, 1u, 2u})
      for (unsigned n = 0; n < 2; ++n) for (unsigned immr = 0; immr < 64; ++immr) for (unsigned imms = 0; imms < 64; ++imms) {
        const auto masks = decode_bit_masks(n, imms, immr, true, 64);
        if (!masks) continue;
        const std::uint32_t op = 0x92000000u | opc << 29 | n << 22 | immr << 16 | imms << 10;
        const std::string name = std::string(opc == 0 ? "AND" : opc == 1 ? "ORR" : "EOR") + " #" + hex(masks->wmask);
        cpu.load({op | 2u, op, 0x8b080004u, svc});
        for (const auto x : inputs) {
          cpu.run(x);
          const auto expected = opc == 0 ? x & masks->wmask : opc == 1 ? x | masks->wmask : x ^ masks->wmask;
          require(cpu.jit->GetRegister(2) == expected, name + " x=" + hex(x));
          require(cpu.jit->GetRegister(0) == expected, name + " in place x=" + hex(x));
          require(cpu.jit->GetRegister(4) == expected + x, name + " live x=" + hex(x));
          ++cases;
        }
      }
      // ANDS x2, x0, #0xffffffff: flags come from the 64-bit result.
      cpu.load({0xf2407c02u, svc, svc, svc});
      for (const auto x : inputs) {
        cpu.run(x);
        const std::uint64_t r = x & 0xffffffff;
        require(cpu.jit->GetRegister(2) == r, "ANDS value x=" + hex(x));
        require((cpu.jit->GetPstate() >> 28) == (r ? 0u : 4u), "ANDS flags x=" + hex(x));
        ++cases;
      }
      // Word zero-extensions of loads and W reads, the source used once and twice.
      constexpr std::array<std::array<std::uint32_t, 2>, 3> words{{{0x80000001, 0xfffffffe}, {0x7fffffff, 0}, {0x12345678, 0x9abcdef0}}};
      const auto reg = [](unsigned i) { return 0x5a5a5a5a00000000 | i; };
      for (const auto& w : words) {
        alignas(8) std::array<std::uint32_t, 2> data = w;
        const auto x0 = address(data.data());
        const std::uint64_t d0 = w[0], d1 = w[1];
        // ldr w1, [x0]; add x2, x3, w1, uxtw; add x4, x5, w1, uxtw.
        cpu.load({0xb9400001u, 0x8b214062u, 0x8b2140a4u});
        cpu.run(x0);
        require(cpu.jit->GetRegister(1) == d0 && cpu.jit->GetRegister(2) == reg(3) + d0 &&
                cpu.jit->GetRegister(4) == reg(5) + d0, "ldr w uxtw twice d=" + hex(d0));
        // ldr s0, [x0]; ldr w1, [x0, #4]; fmov s2, w1; add x2, x3, w1, uxtw.
        cpu.load({0xbd400000u, 0xb9400401u, 0x1e270022u, 0x8b214062u});
        cpu.run(x0);
        require(cpu.jit->GetVector(0) == A64::Vector{d0, 0}, "ldr s d=" + hex(d0));
        require(cpu.jit->GetVector(2) == A64::Vector{d1, 0}, "fmov s, w of a load d=" + hex(d1));
        require(cpu.jit->GetRegister(1) == d1 && cpu.jit->GetRegister(2) == reg(3) + d1, "ldr w fmov uxtw d=" + hex(d1));
        // ldp w1, w2, [x0]; add x4, x5, w2, uxtw; add x3, x3, w1, uxtw; ldp s0, s1, [x0].
        cpu.load({0x29400801u, 0x8b2240a4u, 0x8b214063u, 0x2d400400u});
        cpu.run(x0);
        require(cpu.jit->GetRegister(1) == d0 && cpu.jit->GetRegister(2) == d1 && cpu.jit->GetRegister(4) == reg(5) + d1 &&
                cpu.jit->GetRegister(3) == reg(3) + d0, "ldp w uxtw d=" + hex(d0));
        require(cpu.jit->GetVector(0) == A64::Vector{d0, 0} && cpu.jit->GetVector(1) == A64::Vector{d1, 0}, "ldp s d=" + hex(d0));
        // add x2, x3, w6, uxtw; add x4, x5, w6, uxtw; add x7, x3, w1, uxtw (W reads, upper bits set).
        const std::uint64_t x6 = 0xdeadbeef00000000 | d0;
        cpu.load({0x8b264062u, 0x8b2640a4u, 0x8b214067u});
        cpu.run(x0, x6);
        require(cpu.jit->GetRegister(2) == reg(3) + d0 && cpu.jit->GetRegister(4) == reg(5) + d0 &&
                cpu.jit->GetRegister(7) == reg(3) + 1, "w read uxtw d=" + hex(d0));
        // ubfx x2, x6, #0, #32 (uxtw); add x4, x6, x2 (source still live); fmov s3, w6.
        cpu.load({0xd3407cc2u, 0x8b0200c4u, 0x1e2700c3u});
        cpu.run(x0, x6);
        require(cpu.jit->GetRegister(2) == d0 && cpu.jit->GetRegister(4) == x6 + d0 &&
                cpu.jit->GetVector(3) == A64::Vector{d0, 0}, "uxtw live source d=" + hex(d0));
        cases += 5;
      }
    }
    std::printf("jit bitfield: ok (%u cases)\n", cases);
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "jit bitfield: %s\n", e.what());
    return 1;
  }
}
