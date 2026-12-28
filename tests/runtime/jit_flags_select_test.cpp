// SPDX-License-Identifier: GPL-3.0-or-later
// CMP; CSEL and CMP; CCMP; CSET in one block, for every condition over edge
// operands, against a reference model. The JIT forwards the compare's flags
// to the selects in registers instead of reloading the stored guest flags,
// and selects directly on host FLAGS while they still hold the compare's
// result: several selects after one compare, immediate operands (CSET) and
// CSINC's add between selects must all keep them intact.
#include <dynarmic/interface/A64/a64.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace {
using namespace Dynarmic;

std::uint64_t address(const void* p) { return reinterpret_cast<std::uintptr_t>(p); }

// NZCV (bits 3..0) of a - b, as SUBS computes it.
unsigned subs_flags(std::uint64_t a, std::uint64_t b) {
  const std::uint64_t r = a - b;
  const unsigned n = r >> 63, z = r == 0, c = a >= b;
  const unsigned v = (((a ^ b) & (a ^ r)) >> 63) & 1;
  return n << 3 | z << 2 | c << 1 | v;
}
unsigned subs_flags32(std::uint32_t a, std::uint32_t b) {
  const std::uint32_t r = a - b;
  const unsigned n = r >> 31, z = r == 0, c = a >= b;
  const unsigned v = (((a ^ b) & (a ^ r)) >> 31) & 1;
  return n << 3 | z << 2 | c << 1 | v;
}
bool holds(unsigned cond, unsigned f) {
  const bool n = f & 8, z = f & 4, c = f & 2, v = f & 1;
  bool r = false;
  switch (cond >> 1) {
  case 0: r = z; break;
  case 1: r = c; break;
  case 2: r = n; break;
  case 3: r = v; break;
  case 4: r = c && !z; break;
  case 5: r = n == v; break;
  case 6: r = n == v && !z; break;
  case 7: r = true; break;
  }
  return (cond & 1) && cond != 15 ? !r : r;
}

class Cpu final : private A64::UserCallbacks {
 public:
  explicit Cpu(bool packed = false, bool baseline = false) {
    A64::UserConfig c;
    c.callbacks = this;
    c.enable_cycle_counting = false;
    c.check_halt_on_memory_access = true;
    c.fastmem_pointer = 0; c.fastmem_address_space_bits = 64; c.silently_mirror_fastmem = false;
    c.enable_register_cache = true;
    if (baseline) c.disabled_host_features = ~std::uint32_t(0);
    if (packed) {
      c.enable_bounded_halt_polling = c.nzcv_exit_liveness = true;
      c.cold_code_region = c.compact_block_links = c.adjacent_block_links = true;
      c.block_alignment = 1;
    }
    jit = std::make_unique<A64::Jit>(c);
  }
  void run(const std::array<std::uint32_t, 5>& code, const std::array<std::uint64_t, 7>& x) {
    jit->ClearCache();
    jit->ClearHalt(HaltReason::UserDefined1);
    for (std::size_t i = 0; i < x.size(); ++i) jit->SetRegister(i, x[i]);
    jit->SetPC(address(code.data()));
    jit->Run();
  }
  std::unique_ptr<A64::Jit> jit;

 private:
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

using u32 = std::uint32_t;
using u64 = std::uint64_t;
constexpr u32 svc = 0xd4000001;

void fp_checks() {
  struct Pair { u64 a, b; unsigned nzcv; bool nan = false, snan = false; };
  unsigned cases = 0;
  for (bool baseline : {false, true}) for (bool wide : {false, true}) {
    const u32 width = wide ? 0x400000 : 0;
    const u64 one = wide ? 0x3ff0000000000000ull : 0x3f800000;
    const u64 sign = wide ? 1ull << 63 : 1ull << 31;
    const u64 inf = wide ? 0x7ff0000000000000ull : 0x7f800000;
    const u64 quiet = inf | (wide ? 1ull << 51 : 1ull << 22);
    Cpu cpu(true, baseline);
    auto& jit = *cpu.jit;
    std::deque<std::array<u32, 6>> blocks;
    for (bool signal : {false, true}) for (unsigned cond = 0; cond < 14; ++cond) {
      // FCMP(E), CSEL, CSET, FCSEL and MRS NZCV. The flags have multiple
      // consumers and remain visible on exit, precluding select fusion.
      const auto& block = blocks.emplace_back(std::array<u32, 6>{
          0x1e212000 | width | (signal ? 16u : 0u), 0x9a840062 | cond << 12,
          0x9a9f07e5 | (cond ^ 1) << 12, 0x1e240c62 | width | cond << 12, 0xd53b4206, svc});
      for (Pair p : {Pair{0, sign, 6}, Pair{one, one, 6}, Pair{one, 0, 2}, Pair{0, one, 8},
                     Pair{sign | inf, one, 8}, Pair{inf, sign | inf, 2}, Pair{quiet, one, 3, true},
                     Pair{0, sign | quiet, 3, true}, Pair{inf | 1, one, 3, true, true}, Pair{one, inf | 1, 3, true, true}}) {
        jit.SetVector(0, {p.a, ~0ull});
        jit.SetVector(1, {p.b, ~0ull});
        jit.SetVector(3, {one, ~0ull});
        jit.SetVector(4, {sign, ~0ull});
        jit.SetRegister(3, 33);
        jit.SetRegister(4, 44);
        jit.SetFpsr(0x10);  // Sticky inexact must survive.
        jit.SetPstate(0xf0000000);
        jit.ClearHalt(HaltReason::UserDefined1);
        jit.SetPC(address(block.data()));
        jit.Run();
        const bool yes = holds(cond, p.nzcv);
        require(jit.GetRegister(2) == (yes ? 33u : 44u) && jit.GetRegister(5) == yes, "FP CSEL/CSET");
        require(jit.GetVector(2) == A64::Vector{yes ? one : sign, 0}, "FP FCSEL");
        require(jit.GetPstate() == p.nzcv << 28 && jit.GetRegister(6) == p.nzcv << 28, "FP NZCV");
        require(jit.GetFpsr() == (0x10u | u32(p.snan || (signal && p.nan))), "FP FPSR");
        ++cases;
      }
    }
  }
  std::printf("jit_fp_flags: %u cases passed\n", cases);
}

template<class Float>
void fp_benchmark() {
  constexpr bool wide = sizeof(Float) == 8;
  constexpr u32 width = wide ? 0x400000 : 0;
  constexpr unsigned n = 125000;
  std::vector<Float> data(n);
  unsigned expected = 0;
  u64 flags = 0;
  u32 seed = 42;
  for (auto& x : data) {
    seed = 1664525u * seed + 1013904223u;
    x = Float(int(seed >> 29) - 3);
    expected += x > 0;
    flags += u64(x > 0 ? 2 : x < 0 ? 8 : 6) << 28;
  }
  const Float maximum = *std::max_element(data.begin(), data.end());
  const Float previous_max = *std::max_element(data.begin(), data.end() - 1);
  Cpu cpu(true);
  auto& jit = *cpu.jit;
  std::deque<std::array<u32, 8>> blocks;
  enum Kind { Cset, Csel, Fcsel, Read, Conditional, Maximum, Fused };
  for (auto kind : {Cset, Csel, Fcsel, Read, Conditional, Maximum, Fused}) {
    const char* names[]{"cset", "csel", "fcsel", "mrs", "fccmp", "maximum", "fused"};
    std::array<double, 24> samples{};
    for (auto& ns : samples) {
      // Count positives, sum NZCV or propagate the maximum into the next compare.
      // The fused control overwrites NZCV with CMN before the loop edge.
      auto& block = blocks.emplace_back();
      unsigned i = 0;
      block[i++] = wide ? 0xfc408400 : 0xbc404400;  // LDR D0/S0,[X0],#size
      block[i++] = 0x1e212000 | width;  // FCMP 0,1
      if (kind == Conditional) block[i++] = 0x1e21c404 | width;  // FCCMP 0,1,#4,GT
      if (kind == Maximum) {
        block[i++] = 0x1e21cc01 | width;  // FCSEL 1,0,1,GT
      } else if (kind == Fcsel) {
        block[i++] = 0x1e24cc62 | width;  // FCSEL 2,3,4,GT
        block[i++] = 0x1e2228c6 | width;  // FADD 6,6,2
      } else if (kind == Csel) {
        block[i++] = 0x9a84c062;  // CSEL X2,X3,X4,GT
        block[i++] = 0x8b0200c6;  // ADD X6,X6,X2
      } else {
        block[i++] = kind == Read ? 0xd53b4205 : 0x9a9fd7e5;  // MRS X5,NZCV or CSET X5,GT
        block[i++] = 0x8b0500c6;  // ADD X6,X6,X5
      }
      if (kind == Fused) block[i++] = 0xb10003df;  // CMN X30,#0
      block[i++] = 0xd10004e7;  // SUB X7,X7,#1
      block[i] = 0xb5000007 | ((0u - i) & 0x7ffffu) << 5;  // CBNZ X7,loop
      block[i + 1] = svc;
      const auto run = [&](unsigned count) {
        jit.ClearHalt(HaltReason::UserDefined1);
        jit.SetRegister(0, address(data.data()));
        jit.SetRegister(3, 1);
        jit.SetRegister(4, 0);
        jit.SetRegister(6, 0);
        jit.SetRegister(7, count);
        jit.SetRegister(30, 0);
        jit.SetVector(1, {});
        jit.SetVector(3, {wide ? 0x3ff0000000000000ull : 0x3f800000u, 0});
        jit.SetVector(4, {});
        jit.SetVector(6, {});
        jit.SetPC(address(block.data()));
        jit.Run();
      };
      run(256);
      const auto start = std::chrono::steady_clock::now();
      run(n);
      ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / n;
      if (kind == Fcsel || kind == Maximum) {
        using Bits = std::conditional_t<wide, u64, u32>;
        const auto value = kind == Maximum ? maximum : Float(expected);
        require(jit.GetVector(kind == Maximum ? 1 : 6) == A64::Vector{std::bit_cast<Bits>(value), 0}, "FP reduction");
      } else {
        require(jit.GetRegister(6) == (kind == Read ? flags : expected), "FP count");
      }
      const auto rhs = kind == Maximum ? previous_max : Float(0);
      u32 final = data.back() > rhs ? 2 : data.back() < rhs ? 8 : 6;
      if (kind == Fused || (kind == Conditional && data.back() <= 0)) final = 4;
      require(jit.GetPstate() == final << 28 && jit.GetFpsr() == 0, "FP scan flags");
    }
    std::sort(samples.begin(), samples.end());
    const auto median = (samples[samples.size() / 2] + samples[samples.size() / 2 - 1]) / 2;
    std::printf("fpcc case=%s%u iterations=%u layouts=%zu ns=%.3f\n", names[kind], wide ? 64 : 32, n, samples.size(), median);
  }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc == 2 && std::string(argv[1]) == "fp") {
      fp_checks();
      fp_benchmark<float>();
      fp_benchmark<double>();
      return 0;
    }
    require(argc == 1, "usage: jit_flags_select_test [fp]");
    constexpr std::array<std::uint64_t, 7> edges{0, 1, 2, 0x7fffffffffffffff, 0x8000000000000000, 0xffffffffffffffff, 0x123456789};
    constexpr std::uint32_t cmp = 0xeb01001f, svc = 0xd4000001, nop = 0xd503201f;
    Cpu cpu;
    unsigned cases = 0;
    for (const auto a : edges) for (const auto b : edges) {
      const unsigned flags = subs_flags(a, b);
      for (unsigned cond = 0; cond < 16; ++cond) {
        // CMP x0,x1; CSEL x2,x3,x4,cond.
        cpu.run({cmp, 0x9a840062 | cond << 12, svc, nop, nop}, {a, b, 0, 33, 44, 0, 0});
        require(cpu.jit->GetRegister(2) == (holds(cond, flags) ? 33u : 44u), "csel cond " + std::to_string(cond));
        require((cpu.jit->GetPstate() >> 28) == flags, "csel left guest flags");
        // CMP x0,x1; CCMP x5,x6,#0b1010,cond; CSET x2,cond2 (CSINC x2,xzr,xzr,!cond2).
        const unsigned cond2 = (cond * 7 + 3) % 14;
        const auto c5 = edges[(cond + 1) % edges.size()], c6 = edges[(cond + 4) % edges.size()];
        cpu.run({cmp, 0xfa4600aa | cond << 12, 0x9a9f07e2 | (cond2 ^ 1) << 12, svc, nop}, {a, b, 0, 0, 0, c5, c6});
        const unsigned after = holds(cond, flags) ? subs_flags(c5, c6) : 0b1010;
        require(cpu.jit->GetRegister(2) == (holds(cond2, after) ? 1u : 0u), "ccmp cond " + std::to_string(cond));
        require((cpu.jit->GetPstate() >> 28) == after, "ccmp guest flags");
        // CMP x0,x1; CSEL x2,x3,x4,cond; CSET x5,cond2; CSEL x6,x4,x3,cond3.
        const unsigned cond3 = (cond * 5 + 1) % 16;
        cpu.run({cmp, 0x9a840062 | cond << 12, 0x9a9f07e5 | (cond2 ^ 1) << 12, 0x9a830086 | cond3 << 12, svc},
                {a, b, 0, 33, 44, 0, 0});
        require(cpu.jit->GetRegister(2) == (holds(cond, flags) ? 33u : 44u), "multi csel cond " + std::to_string(cond));
        require(cpu.jit->GetRegister(5) == (holds(cond2, flags) ? 1u : 0u), "multi cset cond " + std::to_string(cond2));
        require(cpu.jit->GetRegister(6) == (holds(cond3, flags) ? 44u : 33u), "multi csel cond " + std::to_string(cond3));
        require((cpu.jit->GetPstate() >> 28) == flags, "multi left guest flags");
        // CMP w0,w1; CSEL w2,w3,w4,cond; CSINC x5,x3,x4,cond3 (adds between selects).
        const unsigned flags32 = subs_flags32(std::uint32_t(a), std::uint32_t(b));
        const std::uint64_t x3 = 0xfffffffe00000021, x4 = 0x100000002c;
        cpu.run({0x6b01001f, 0x1a840062 | cond << 12, 0x9a840465 | cond3 << 12, svc, nop}, {a, b, 0, x3, x4, 0, 0});
        require(cpu.jit->GetRegister(2) == (holds(cond, flags32) ? std::uint32_t(x3) : std::uint32_t(x4)), "w csel cond " + std::to_string(cond));
        require(cpu.jit->GetRegister(5) == (holds(cond3, flags32) ? x3 : x4 + 1), "csinc cond " + std::to_string(cond3));
        require((cpu.jit->GetPstate() >> 28) == flags32, "w guest flags");
        cases += 4;
      }
    }
    std::printf("jit flags select: ok (%u cases)\n", cases);
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "jit flags select: %s\n", e.what());
    return 1;
  }
}
