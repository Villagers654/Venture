#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/exclusive_monitor.h>
#include <array>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>
#include "fp_round_instructions.h"

namespace {
struct Format {
  unsigned bits, fraction, bias;
  std::uint64_t sign, fraction_mask, exponent_mask, quiet;
  constexpr explicit Format(unsigned n) : bits(n), fraction(n == 16 ? 10 : n == 32 ? 23 : 52),
      bias(n == 16 ? 15 : n == 32 ? 127 : 1023), sign(1ull << (n - 1)),
      fraction_mask((1ull << fraction) - 1), exponent_mask(sign - 1 - fraction_mask),
      quiet(1ull << (fraction - 1)) {}
  constexpr std::uint64_t Integer(std::uint64_t n) const {
    if (!n) return 0;
    const auto top = std::bit_width(n) - 1;
    return (std::uint64_t(top + bias) << fraction) | ((n - (1ull << top)) << (fraction - top));
  }
};
struct Expected { std::uint64_t bits; std::uint32_t flags; };

// Independent unsigned-integer oracle. Split the IEEE significand at the
// binary point and compare the discarded bits with exactly one half. It uses
// neither host FP rounding nor Dynarmic's software FP implementation.
constexpr Expected Reference(const Format& f, std::uint64_t raw, unsigned mode, bool exact,
                   bool standard = false, bool flush = false, bool default_nan = false) {
  const auto sign = raw & f.sign, magnitude = raw & (f.sign - 1);
  const auto exponent = (raw & f.exponent_mask) >> f.fraction;
  const auto fraction = raw & f.fraction_mask;
  if ((raw & f.exponent_mask) == f.exponent_mask) {
    if (!fraction) return {raw, 0};
    return {standard || default_nan ? f.exponent_mask | f.quiet : raw | f.quiet,
            fraction & f.quiet ? 0u : 1u};
  }
  if (!magnitude) return {raw, 0};
  if (!exponent && (standard || flush)) return {sign, 128}; // A32 standard FPCR flushes input.
  const auto significand = fraction | (exponent ? 1ull << f.fraction : 0);
  const int power = int(exponent ? exponent : 1) - int(f.bias);
  if (power >= int(f.fraction)) return {raw, 0};
  const auto shift = unsigned(int(f.fraction) - power);
  auto integer = shift >= 64 ? 0 : significand >> shift;
  const auto discarded = shift >= 64 ? significand : significand & ((1ull << shift) - 1);
  if (!discarded) return {raw, 0};
  const bool over_half = shift < 64 && discarded > (1ull << (shift - 1));
  const bool half = shift < 64 && discarded == (1ull << (shift - 1));
  bool increment = false;
  switch (mode) {
    case 0: increment = over_half || (half && (integer & 1)); break;
    case 1: increment = !sign; break;
    case 2: increment = sign != 0; break;
    case 3: break;
    case 4: increment = over_half || half; break;
    default: throw std::runtime_error("invalid reference rounding mode");
  }
  return {sign | f.Integer(integer + increment), exact ? 16u : 0u};
}

static_assert(Format(16).Integer(1) == 0x3c00);
static_assert(Format(32).Integer(1) == 0x3f800000);
static_assert(Format(64).Integer(1) == 0x3ff0000000000000);
static_assert(Reference(Format(64), 0x4002000000000000, 0, true).bits == 0x4000000000000000);
static_assert(Reference(Format(64), 0x4002000000000000, 0, true).flags == 16);

std::vector<std::uint64_t> Inputs(const Format& f) {
  std::vector<std::uint64_t> positive{0, 1, f.fraction_mask,
      1ull << f.fraction, f.exponent_mask - 1, f.exponent_mask,
      f.exponent_mask | f.quiet | 7, f.exponent_mask | 7};
  // Exact quarters, both parities of ties, values adjacent to 0.5 and 1.0.
  for (std::uint64_t quarters : {1, 2, 3, 4, 5, 6, 7, 9, 10, 14, 31}) {
    const auto top = std::bit_width(quarters) - 1;
    positive.push_back((std::uint64_t(top + f.bias - 2) << f.fraction) |
                       ((quarters - (1ull << top)) << (f.fraction - top)));
  }
  const auto half = std::uint64_t(f.bias - 1) << f.fraction;
  const auto one = std::uint64_t(f.bias) << f.fraction;
  for (auto v : {half - 1, half + 1, one - 1, one + 1}) positive.push_back(v);
  auto result = positive;
  for (auto v : positive) result.push_back(v | f.sign);
  return result;
}

class Callbacks final : public Dynarmic::A64::UserCallbacks, public Dynarmic::A32::UserCallbacks {
 public:
  std::vector<std::uint32_t> code;
  Dynarmic::A64::Jit* a64 = nullptr;
  Dynarmic::A32::Jit* a32 = nullptr;
  std::optional<std::uint32_t> Fetch(std::uint64_t pc) {
    return pc >= 0x1000 && (pc - 0x1000) / 4 < code.size()
        ? std::optional(code.at((pc - 0x1000) / 4)) : std::nullopt;
  }
  std::optional<std::uint32_t> MemoryReadCode(std::uint64_t pc) override { return Fetch(pc); }
  std::optional<std::uint32_t> MemoryReadCode(std::uint32_t pc) override { return Fetch(pc); }
  std::uint64_t MemoryRead(std::uint64_t, std::size_t) override { throw std::runtime_error("unexpected data read"); }
  std::uint64_t MemoryRead(std::uint32_t, std::size_t) override { throw std::runtime_error("unexpected data read"); }
  void MemoryWrite(std::uint64_t, std::uint64_t, std::size_t) override { throw std::runtime_error("unexpected data write"); }
  void MemoryWrite(std::uint32_t, std::uint64_t, std::size_t) override { throw std::runtime_error("unexpected data write"); }
  Dynarmic::A64::Vector MemoryRead128(std::uint64_t) override { throw std::runtime_error("unexpected read128"); }
  void MemoryWrite128(std::uint64_t, Dynarmic::A64::Vector) override { throw std::runtime_error("unexpected write128"); }
  std::uint64_t MemoryAtomic(std::uint64_t, std::size_t, Dynarmic::A64::AtomicOp, std::uint64_t, std::uint64_t) override { throw std::runtime_error("unexpected atomic"); }
  Dynarmic::A64::Vector MemoryAtomicCompareAndSwap128(std::uint64_t, Dynarmic::A64::Vector, Dynarmic::A64::Vector) override { throw std::runtime_error("unexpected CASP"); }
  void CallSVC(std::uint32_t) override { if (a64) a64->HaltExecution(); else a32->HaltExecution(); }
  void ExceptionRaised(std::uint64_t, Dynarmic::A64::Exception exception) override {
    if (exception == Dynarmic::A64::Exception::Breakpoint) a64->HaltExecution();
    else throw std::runtime_error("A64 exception");
  }
  void ExceptionRaised(std::uint32_t, Dynarmic::A32::Exception exception) override {
    if (exception == Dynarmic::A32::Exception::Breakpoint) a32->HaltExecution();
    else throw std::runtime_error("A32 exception");
  }
  void AddTicks(std::uint64_t) override {}
  std::uint64_t GetTicksRemaining() override { return 1000000; }
  std::uint64_t GetCNTPCT() override { return 0; }
};

unsigned Mode(const RoundInstruction& inst, unsigned fpcr_mode) {
  if (inst.operation >= 5) return fpcr_mode;
  return inst.operation; // n,p,m,z,a == nearest,plus,minus,zero,away.
}
std::array<std::uint64_t, 2> Pack(const Format& f, unsigned lanes, std::uint64_t raw) {
  std::array<std::uint64_t, 2> result{};
  for (unsigned i = 0; i < lanes; ++i)
    result[i * f.bits / 64] |= raw << (i * f.bits % 64);
  return result;
}
std::array<std::uint64_t, 2> PackCase(const Format& f, unsigned lanes, std::uint64_t raw) {
  auto result = Pack(f, lanes, f.Integer(1));
  const auto offset = (lanes - 1) * f.bits;
  const auto mask = f.bits == 64 ? ~0ull : (1ull << f.bits) - 1;
  result[offset / 64] = (result[offset / 64] & ~(mask << (offset % 64))) | (raw << (offset % 64));
  return result;
}
} // namespace

TEST_CASE("A64 round integral scalar and vector H S D obey independent IEEE expectations") {
  Callbacks callbacks;
  for (const auto& inst : a64_round_instructions) {
    callbacks.code.push_back(inst.word); callbacks.code.push_back(0xd4000001);
  }
  Dynarmic::ExclusiveMonitor monitor(1);
  Dynarmic::A64::UserConfig config;
  config.callbacks = &callbacks; config.global_monitor = &monitor; config.enable_cycle_counting = false;
  // Mask only the JIT's detected SSE4.1 feature; cannot enable absent features.
  for (const auto disabled_features : {0u, 1u << 1}) {
  CAPTURE(disabled_features);
  config.disabled_host_features = disabled_features;
  Dynarmic::A64::Jit cpu(config); callbacks.a64 = &cpu;
  for (unsigned i = 0; i < std::size(a64_round_instructions); ++i) {
    const auto& inst = a64_round_instructions[i]; const Format format(inst.bits);
    for (const bool fz : {false, true}) for (unsigned mode = 0; mode < 4; ++mode) for (auto raw : Inputs(format)) {
      INFO(std::string(inst.name));
      CAPTURE(mode);
      CAPTURE(raw);
      CAPTURE(fz);
      const auto expected = Reference(format, raw, Mode(inst, mode), inst.operation == 6, false, fz && inst.bits != 16);
      cpu.SetFpcr((mode << 22) | (fz ? 1u << 24 : 0)); cpu.SetFpsr(2); // Preserve an unrelated sticky DZC.
      auto input = PackCase(format, inst.lanes, raw);
      if (inst.vector && inst.lanes * inst.bits == 64) input[1] = 0x7f80000100000001;
      cpu.SetVector(1, input); cpu.SetVector(0, {~0ull, ~0ull});
      cpu.SetPC(0x1000 + i * 8); cpu.Run();
      CHECK(cpu.GetVector(0) == PackCase(format, inst.lanes, expected.bits));
      CHECK((cpu.GetFpsr() & 0x9f) == (expected.flags | 2));
      // A non-exact operation must preserve an already-set IXC too.
      cpu.SetFpsr(16); cpu.SetPC(0x1000 + i * 8); cpu.Run();
      CHECK((cpu.GetFpsr() & 16) == 16);
    }
  }
  }
}

TEST_CASE("A32 VRINTA preserves adjacent S and D registers and FPSCR flags") {
  using namespace Dynarmic;
  Callbacks callbacks;
  struct Op { std::uint32_t word; unsigned bits, lanes; };
  constexpr Op ops[]{
      {0xfeb80a41, 32, 1}, {0xfeb80b41, 64, 1}, // s0,s2 and d0,d1
      {0xf3ba0501, 32, 2}, {0xf3ba0542, 32, 4}, // d0,d1 and q0,q1
  };
  for (auto op : ops) callbacks.code.insert(callbacks.code.end(), {op.word, 0xef000001});
  ExclusiveMonitor monitor(1);
  A32::UserConfig config{&callbacks};
  config.global_monitor = &monitor;
  config.enable_cycle_counting = false;
  for (bool fast : {false, true}) for (auto disabled : {0u, 0x0ff8u, 0x0ffeu}) {
    CAPTURE(fast);
    if (fast) {
      config.unsafe_optimizations = true;
      config.optimizations |= OptimizationFlag::Unsafe_InaccurateNaN;
    }
    CAPTURE(disabled);
    config.disabled_host_features = disabled;
    A32::Jit cpu(config);
    callbacks.a32 = &cpu;
    for (unsigned i = 0; i < std::size(ops); ++i) {
      const auto op = ops[i];
      const Format format(op.bits);
      CAPTURE(i);
      for (unsigned mode = 0; mode < 16; ++mode) for (auto raw : Inputs(format)) {
        CAPTURE(mode);
        CAPTURE(raw);
        const auto expected = Reference(format, raw, 4, false, op.lanes > 1, mode & 4, mode & 8);
        const auto input = PackCase(format, op.lanes, raw);
        const auto output = PackCase(format, op.lanes, expected.bits);
        cpu.ClearHalt();
        cpu.SetCpsr(0x10);
        cpu.SetFpscr((mode << 22) | 2);
        auto& regs = cpu.ExtRegs();
        regs.fill(0x7f800001);
        const unsigned size = op.bits * op.lanes / 8;
        std::memcpy(&regs[op.lanes == 4 ? 4 : 2], input.data(), size);
        auto want = regs;
        std::memcpy(want.data(), output.data(), size);
        cpu.Regs()[15] = 0x1000 + i * 8;
        cpu.Run();
        REQUIRE(cpu.ExtRegs() == want);
        REQUIRE(cpu.Fpscr() == ((mode << 22) | 2 | expected.flags));
      }
    }
  }
}

TEST_CASE("UserConfig aggregates retain existing positional arguments") {
  Callbacks callbacks;
  Dynarmic::A32::UserConfig arm{&callbacks};
  CHECK(arm.callbacks == &callbacks);
  CHECK(arm.disabled_host_features == 0);
  Dynarmic::A64::UserConfig a64{};
  CHECK(a64.disabled_host_features == 0);
}

TEST_CASE("A32 VMRS mode masks preserve dynamic FPSCR bits") {
  using namespace Dynarmic;
  constexpr std::uint32_t read = 0xeef12a10, write = 0xeee14a10, stop = 0xef000001;
  struct Mask { std::uint32_t instruction, bits; };
  constexpr Mask masks[]{
      {0xe2122403, 0x03000000}, // ands r2,r2,#FZ|DN
      {0xe2022503, 0x00c00000}, // rounding
      {0xe2022407, 0x07000000}, // AHP|DN|FZ
      {0xe2022807, 0x00070000}, // vector length
      {0xe2022603, 0x00300000}, // stride
      {0xe202240f, 0x0f000000}, // includes QC
      {0xe202220f, 0xf0000000}, // NZCV
      {0xe202209f, 0x0000009f}, // exceptions
      {0xe0022005, 0x0300009f}}; // register mask in r5
  for (const auto disable : {no_optimizations, OptimizationFlag::ConstProp, OptimizationFlag::GetSetElimination}) {
    Callbacks callbacks;
    for (auto test : masks) callbacks.code.insert(callbacks.code.end(), {write, read, test.instruction, stop});
    const auto multi = 0x1000u + 4 * static_cast<std::uint32_t>(callbacks.code.size());
    // Keep the unmasked r2, and also consume the mode bits via r3.
    callbacks.code.insert(callbacks.code.end(), {read, 0xe2023403, stop});
    // A flag raised just before the read must be visible to the mask.
    callbacks.code.insert(callbacks.code.end(), {0xee801a20, read, 0xe202209f, stop}); // vdiv.f32 s2,s0,s1
    ExclusiveMonitor monitor(1);
    A32::UserConfig config{&callbacks};
    config.global_monitor = &monitor;
    config.optimizations &= ~disable;
    config.enable_cycle_counting = false;
    A32::Jit cpu(config);
    callbacks.a32 = &cpu;
    for (unsigned mode = 0; mode < 16; ++mode) for (auto flags : {0u, 0xa800009fu, 0x50000002u}) {
      const auto value = (mode << 22) | flags | 0x04230000u;
      for (unsigned i = 0; i < std::size(masks); ++i) {
        CAPTURE(value);
        CAPTURE(i);
        cpu.ClearHalt();
        cpu.SetCpsr(0x10);
        cpu.SetFpscr(0);
        cpu.Regs()[4] = value;
        cpu.Regs()[5] = masks[i].bits ^ (flags & 0x8f);
        cpu.Regs()[15] = 0x1000 + i * 16;
        cpu.Run();
        const auto mask = i + 1 == std::size(masks) ? cpu.Regs()[5] : masks[i].bits;
        REQUIRE(cpu.Regs()[2] == (value & mask));
        REQUIRE(cpu.Fpscr() == value);
        if (!i) REQUIRE(bool(cpu.Cpsr() & (1u << 30)) == !(value & mask));
      }
      cpu.ClearHalt();
      cpu.Regs()[15] = multi;
      cpu.Run();
      REQUIRE(cpu.Regs()[2] == value);
      REQUIRE(cpu.Regs()[3] == (value & 0x03000000));
    }
    cpu.ClearHalt();
    cpu.SetFpscr(0x10);
    cpu.ExtRegs()[0] = 0x3f800000;
    cpu.ExtRegs()[1] = 0;
    cpu.Regs()[15] = multi + 12;
    cpu.Run();
    REQUIRE(cpu.Regs()[2] == 0x12);
  }
}

TEST_CASE("status register reads include new exceptions and saturation without clobbering prior bits") {
  using namespace Dynarmic;
  constexpr std::uint32_t qc = 1u << 27;
  struct Division { std::uint32_t a, b, flags; };
  constexpr Division divisions[]{
      {0, 0, 1},                         // invalid
      {0x3f800000, 0, 2},                // divide by zero
      {0x7f7fffff, 0x3f000000, 4 | 16},  // overflow
      {0x00800000, 0x40400000, 8 | 16},  // underflow
      {0x3f800000, 0x40400000, 16},      // inexact
      {0x3f800000, 0x40000000, 0}};
  SUBCASE("A64 MSR and MRS") {
    Callbacks callbacks;
    callbacks.code = {
        0xd51b4425, 0xd53b4422, // msr fpsr,x5 / mrs x2,fpsr
        0x1e211804, 0xd53b4423, // fdiv s4,s0,s1 / mrs x3,fpsr
        0x4e280ce6, 0xd53b4424, // sqadd v6.16b,v7.16b,v8.16b / mrs x4,fpsr
        0xd51b443f, 0xd53b4429, 0xd4000021}; // msr fpsr,xzr / mrs x9,fpsr / svc
    ExclusiveMonitor monitor(1);
    A64::UserConfig config;
    config.callbacks = &callbacks;
    config.global_monitor = &monitor;
    config.enable_cycle_counting = false;
    A64::Jit cpu(config);
    callbacks.a64 = &cpu;
    for (auto value : {0u, 0x80u, 0x9fu, qc, 0xffffffffu}) for (auto [a, b, flags] : divisions) {
      // The existing backends differ on reserved bits. Compare an all-ones
      // MSR against the backend's public setter, and compute live flags below.
      cpu.SetFpsr(value);
      const auto initial = value == 0xffffffffu ? cpu.GetFpsr() : value;
      CAPTURE(value);
      CAPTURE(flags);
      cpu.ClearHalt();
      cpu.SetFpsr(0x9f);
      cpu.SetRegister(5, value);
      cpu.SetVector(0, {a, 0});
      cpu.SetVector(1, {b, 0});
      cpu.SetVector(7, {0, 0x7f00000000000000ull});
      cpu.SetVector(8, {0, 0x0100000000000000ull});
      cpu.SetPC(0x1000);
      cpu.Run();
      CHECK(cpu.GetRegister(2) == initial);
      CHECK(cpu.GetRegister(3) == (initial | flags));
      CHECK(cpu.GetRegister(4) == (initial | flags | qc));
      CHECK(cpu.GetRegister(9) == 0);
      CHECK(cpu.GetFpsr() == 0);
    }
  }
  SUBCASE("A32 VMRS with separate VFP and Advanced SIMD flags") {
    Callbacks callbacks;
    callbacks.code = {
        0xeef12a10,              // vmrs r2,fpscr
        0xee802a20, 0xeef13a10, // vdiv.f32 s4,s0,s1 / vmrs r3,fpscr
        0xf208605a, 0xeef14a10, // vqadd.s8 q3,q4,q5 / vmrs r4,fpscr
        0xf20ecd60, 0xeef15a10, 0xef000001}; // vadd.f32 q6,q7,q8 / vmrs r5,fpscr / svc
    ExclusiveMonitor monitor(1);
    A32::UserConfig config{&callbacks};
    config.global_monitor = &monitor;
    config.enable_cycle_counting = false;
    A32::Jit cpu(config);
    callbacks.a32 = &cpu;
    for (auto initial : {0u, 0xa0000080u, 0x58000012u}) for (auto [a, b, flags] : divisions) {
      CAPTURE(initial);
      CAPTURE(flags);
      cpu.ClearHalt();
      cpu.SetCpsr(0x10);
      cpu.SetFpscr(initial);
      cpu.ExtRegs()[0] = a;
      cpu.ExtRegs()[1] = b;
      cpu.ExtRegs()[19] = 0x7f000000;
      cpu.ExtRegs()[23] = 0x01000000;
      cpu.ExtRegs()[28] = 0x7f800000;
      cpu.ExtRegs()[32] = 0xff800000;
      cpu.Regs()[15] = 0x1000;
      cpu.Run();
      CHECK(cpu.Regs()[2] == initial);
      CHECK(cpu.Regs()[3] == (initial | flags));
      CHECK(cpu.Regs()[4] == (initial | flags | qc));
      CHECK(cpu.Regs()[5] == (initial | flags | qc | 1));
      CHECK(cpu.Fpscr() == cpu.Regs()[5]);
    }
  }
}

TEST_CASE("masked status reads track saturation, IDC, and a simultaneous full read") {
  using namespace Dynarmic;
  constexpr unsigned qc = 1u << 27;
  constexpr unsigned initial = 0x92;
  Callbacks callbacks;
  ExclusiveMonitor monitor(1);
  const auto check = [&](auto reg) {
    CHECK(reg(2) == 0);
    CHECK(reg(3) == 0x80);
    CHECK(reg(4) == qc);
    CHECK(reg(5) == qc);
    CHECK(reg(6) == 0x80);
    CHECK(reg(7) == (initial | qc));
    CHECK(reg(8) == qc);
  };
  SUBCASE("A64") {
    callbacks.code = {
        0xd53b4422, 0x12050042, 0xd53b4423, 0x12190063, // QC and IDC before saturation
        0x4e280ce6, 0xd53b4424, 0x92650084,             // sqadd / mrs / and x4,x4,#QC
        0xd53b4425, 0x121900a6, 0x120500a5,             // one read, two masks
        0xd53b4427, 0x120500e8, 0xd4000021};            // retain full x7
    A64::UserConfig config;
    config.callbacks = &callbacks;
    config.global_monitor = &monitor;
    config.enable_cycle_counting = false;
    A64::Jit cpu(config);
    callbacks.a64 = &cpu;
    cpu.SetFpsr(initial);
    cpu.SetVector(7, {0, 0x7f00000000000000ull});
    cpu.SetVector(8, {0, 0x0100000000000000ull});
    cpu.SetPC(0x1000);
    cpu.Run();
    check([&](unsigned i) { return cpu.GetRegister(i); });
  }
  SUBCASE("A32") {
    callbacks.code = {
        0xeef12a10, 0xe2022302, 0xeef13a10, 0xe2033080,
        0xf208605a, 0xeef14a10, 0xe2044302, // vqadd.s8 / vmrs / and r4,r4,#QC
        0xeef15a10, 0xe2056080, 0xe2055302,
        0xeef17a10, 0xe2078302, 0xef000001};
    A32::UserConfig config{&callbacks};
    config.global_monitor = &monitor;
    config.enable_cycle_counting = false;
    A32::Jit cpu(config);
    callbacks.a32 = &cpu;
    cpu.SetCpsr(0x10);
    cpu.SetFpscr(initial);
    cpu.ExtRegs()[19] = 0x7f000000;
    cpu.ExtRegs()[23] = 0x01000000;
    cpu.Regs()[15] = 0x1000;
    cpu.Run();
    check([&](unsigned i) { return cpu.Regs()[i]; });
  }
}

TEST_CASE("A64 writing FPCR preserves live exceptions and switches host rounding and flush modes") {
  using namespace Dynarmic;
  Callbacks callbacks;
  for (auto write : {0xd51b4405u, 0xd51b441fu}) { // msr fpcr,x5 or msr fpcr,xzr
    callbacks.code.insert(callbacks.code.end(), {
        0x1e211804, write, 0xd53b4402, 0xd53b4423, // fdiv s4,s0,s1 / msr / mrs x2,fpcr / mrs x3,fpsr
        0x1e2828e6, 0x1e2b2949, 0x1e2e29ac, 0xd4000021}); // three fadds / svc
  }
  ExclusiveMonitor monitor(1);
  A64::UserConfig config;
  config.callbacks = &callbacks;
  config.global_monitor = &monitor;
  config.enable_cycle_counting = false;
  A64::Jit cpu(config);
  callbacks.a64 = &cpu;
  for (unsigned previous = 0; previous < 8; ++previous) for (unsigned mode = 0; mode <= 16; ++mode) {
    const bool clear = mode == 16;
    const unsigned control = clear ? 0 : mode << 22;
    CAPTURE(previous);
    CAPTURE(mode);
    cpu.ClearHalt();
    cpu.SetFpcr(previous << 22);
    cpu.SetFpsr(0x08000010);
    cpu.SetRegister(5, control);
    cpu.SetVector(0, {0x3f800000, 0});
    cpu.SetVector(1, {0, 0});
    // Half an ulp above +1 and below -1, then the least normal minus
    // the largest subnormal. These consume the new rounding and FZ modes.
    cpu.SetVector(7, {0x3f800000, 0});
    cpu.SetVector(8, {0x33800000, 0});
    cpu.SetVector(10, {0xbf800000, 0});
    cpu.SetVector(11, {0xb3800000, 0});
    cpu.SetVector(13, {0x00800000, 0});
    cpu.SetVector(14, {0x807fffff, 0});
    cpu.SetPC(clear ? 0x1020 : 0x1000);
    cpu.Run();
    CHECK(cpu.GetRegister(2) == control);
    CHECK(cpu.GetRegister(3) == 0x08000012);
    CHECK(cpu.GetVector(6)[0] == 0x3f800000u + ((mode & 3) == 1));
    CHECK(cpu.GetVector(9)[0] == 0xbf800000u + ((mode & 3) == 2));
    CHECK(cpu.GetVector(12)[0] == ((mode & 4) ? 0x00800000u : 1u));
    CHECK((cpu.GetFpsr() & 0x08000012) == 0x08000012);
  }
}

TEST_CASE("A64 FPCR write benchmark" * doctest::skip()) {
  using namespace Dynarmic;
  Callbacks callbacks;
  ExclusiveMonitor monitor(1);
  A64::UserConfig config;
  config.callbacks = &callbacks;
  config.global_monitor = &monitor;
  config.enable_cycle_counting = false;
  A64::Jit cpu(config);
  callbacks.a64 = &cpu;
  struct Case { const char* name; std::uint32_t start, toggle; bool clear; };
  constexpr Case cases[]{
      {"same", 1, 0, false}, {"round", 1, 3, false}, {"flush", 0, 4, false},
      {"default_nan", 0, 8, false}, {"clear", 0, 0, true}};
  constexpr unsigned count = 131074;
  for (auto [name, first, toggle, clear] : cases) {
    std::array<double, 7> samples{};
    for (auto& ns : samples) {
      const auto pc = 0x1000 + 4 * callbacks.code.size();
      callbacks.code.insert(callbacks.code.end(), {
          clear ? 0xd51b441fu : 0xd51b4405u, 0xd53b4402, // msr / mrs
          0x0b020063, 0x4a0600a5, // add w3,w3,w2 / eor w5,w5,w6
          0x71000400, 0x54ffff61, 0xd4000021}); // subs / b.ne / svc
      const auto run = [&](unsigned n) {
        cpu.ClearHalt();
        cpu.SetFpcr(0);
        cpu.SetFpsr(0x92);
        cpu.SetRegister(0, n);
        cpu.SetRegister(3, 0);
        cpu.SetRegister(5, first << 22);
        cpu.SetRegister(6, toggle << 22);
        cpu.SetPC(pc);
        cpu.Run();
      };
      run(256);
      const auto start = std::chrono::steady_clock::now();
      run(count);
      ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / count;
      REQUIRE(cpu.GetRegister(0) == 0);
      REQUIRE(cpu.GetRegister(3) == ((first + (first ^ toggle)) << 22) * (count / 2));
      REQUIRE(cpu.GetFpcr() == ((first ^ toggle) << 22));
      REQUIRE(cpu.GetFpsr() == 0x92);
    }
    std::sort(samples.begin(), samples.end());
    std::printf("fpcr case=%s ns=%.3f iterations=%u layouts=%zu\n", name, samples[3], count, samples.size());
  }
}

TEST_CASE("A64 live FPSR benchmark" * doctest::skip()) {
  using namespace Dynarmic;
  Callbacks callbacks;
  ExclusiveMonitor monitor(1);
  A64::UserConfig config;
  config.callbacks = &callbacks;
  config.global_monitor = &monitor;
  config.enable_cycle_counting = false;
  A64::Jit cpu(config);
  callbacks.a64 = &cpu;
  struct Case { const char* name; std::uint32_t instruction, status, mask_op = 0, mask = ~0u; };
  constexpr Case cases[]{
      {"read", 0, 0x08000090}, {"write_read", 0xd51b4425, 0x08000012}, // msr fpsr,x5
      {"divide_read", 0x1e211804, 0x08000092}, // fdiv s4,s0,s1
      {"clear_read", 0xd51b443f, 0},           // msr fpsr,xzr
      {"qc", 0, 0x08000090, 0x12050042, 1u << 27},
      {"idc", 0, 0x08000090, 0x92790042, 0x80},
      {"exceptions", 0, 0x08000090, 0x12001042, 0x1f}};
  constexpr unsigned count = 262147;
  for (const auto& c : cases) {
    std::array<double, 7> samples{};
    for (auto& ns : samples) {
      const auto pc = 0x1000 + 4 * callbacks.code.size();
      if (c.instruction) callbacks.code.push_back(c.instruction);
      callbacks.code.push_back(0xd53b4422); // mrs x2,fpsr
      if (c.mask_op) callbacks.code.push_back(c.mask_op);
      callbacks.code.insert(callbacks.code.end(), {
          0x0b020063, 0x52800022, 0x71000400, // add w3,w3,w2 / mov w2,#1 / subs
          c.instruction || c.mask_op ? 0x54ffff61u : 0x54ffff81u, 0xd4000021}); // b.ne / svc
      const auto run = [&](unsigned n) {
        cpu.ClearHalt();
        cpu.SetFpsr(0x08000090);
        cpu.SetVector(0, {0x3f800000, 0});
        cpu.SetVector(1, {0, 0});
        cpu.SetRegister(0, n);
        cpu.SetRegister(3, 0);
        cpu.SetRegister(5, 0x08000012);
        cpu.SetPC(pc);
        cpu.Run();
      };
      run(256);
      const auto start = std::chrono::steady_clock::now();
      run(count);
      ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / count;
      REQUIRE(cpu.GetRegister(0) == 0);
      REQUIRE(cpu.GetRegister(3) == count * (c.status & c.mask));
      REQUIRE(cpu.GetFpsr() == c.status);
    }
    std::sort(samples.begin(), samples.end());
    std::printf("fpsr case=%s ns=%.3f iterations=%u layouts=%zu\n", c.name, samples[3], count, samples.size());
  }
}

TEST_CASE("A32 FPSCR variants of both dispatch targets invalidate together") {
  using namespace Dynarmic;
  Callbacks callbacks;
  ExclusiveMonitor monitor(1);
  A32::UserConfig config{&callbacks};
  config.enable_cycle_counting = false;
  config.global_monitor = &monitor;
  A32::Jit cpu(config);
  callbacks.a32 = &cpu;
  callbacks.code = {
      0xeee15a10, 0xe2811001, 0xe12fff14, // vmsr fpscr,r5 / add r1,r1,#1 / bx r4
      0xeef12a10, 0xe0255006, 0xe0833002, // vmrs r2,fpscr / eor r5,r5,r6 / add r3,r3,r2
      0xe2877001, 0xe2500001, 0x1afffff6, 0xef000001}; // add r7,r7,#1 / subs / bne / svc
  const auto check = [&](unsigned first, unsigned second) {
    for (unsigned bit : {22u, 23u, 24u, 25u, 26u, 16u, 20u}) {
      CAPTURE(bit);
      CAPTURE(first);
      CAPTURE(second);
      constexpr unsigned value = 0x98000012;
      constexpr unsigned count = 18;
      const unsigned toggle = 1u << bit;
      cpu.ClearHalt();
      cpu.SetCpsr(0x10);
      cpu.SetFpscr(value ^ toggle);
      cpu.Regs()[0] = count;
      cpu.Regs()[1] = cpu.Regs()[3] = cpu.Regs()[7] = 0;
      cpu.Regs()[4] = 0x100c;
      cpu.Regs()[5] = value;
      cpu.Regs()[6] = toggle;
      cpu.Regs()[15] = 0x1000;
      cpu.Run();
      REQUIRE(cpu.Regs()[0] == 0);
      REQUIRE(cpu.Regs()[1] == count * first);
      REQUIRE(cpu.Regs()[3] == (count / 2) * (value + (value ^ toggle)));
      REQUIRE(cpu.Regs()[7] == count * second);
      REQUIRE(cpu.Fpscr() == (value ^ toggle));
    }
  };
  check(1, 1);
  callbacks.code[1] = 0xe2811002;
  cpu.InvalidateCacheRange(0x1004, 1);
  check(2, 1);
  callbacks.code[6] = 0xe2877003;
  cpu.InvalidateCacheRange(0x1018, 4);
  check(2, 3);
  cpu.ClearCache();
  callbacks.code[1] = 0xe2811004;
  callbacks.code[6] = 0xe2877005;
  check(4, 5);
}

TEST_CASE("A32 FPSCR dispatch benchmark" * doctest::skip()) {
  using namespace Dynarmic;
  Callbacks callbacks;
  ExclusiveMonitor monitor(1);
  A32::UserConfig config{&callbacks};
  config.enable_cycle_counting = false;
  config.global_monitor = &monitor;
  A32::Jit cpu(config);
  callbacks.a32 = &cpu;
  struct Case { const char* name; unsigned toggle; };
  constexpr Case cases[]{{"steady", 0}, {"round", 1u << 22}, {"flush", 1u << 24}, {"nan", 1u << 25}};
  constexpr unsigned count = 131074;
  constexpr unsigned value = 0x08000012;
  for (const auto& c : cases) {
    std::array<double, 7> samples{};
    for (auto& ns : samples) {
      const auto pc = 0x1000u + 4 * static_cast<std::uint32_t>(callbacks.code.size());
      callbacks.code.insert(callbacks.code.end(), {
          0xeee15a10, 0xeef12a10, 0xe0255006, 0xe0833002, // vmsr / vmrs / eor r5,r5,r6 / add r3,r3,r2
          0xe2877001, 0xe2500001, 0x1afffff8, 0xef000001}); // add r7,r7,#1 / subs / bne / svc
      const auto run = [&](unsigned n) {
        cpu.ClearHalt();
        cpu.SetCpsr(0x10);
        cpu.SetFpscr(value);
        cpu.Regs()[0] = n;
        cpu.Regs()[3] = cpu.Regs()[7] = 0;
        cpu.Regs()[5] = value;
        cpu.Regs()[6] = c.toggle;
        cpu.Regs()[15] = pc;
        cpu.Run();
      };
      run(256);
      const auto start = std::chrono::steady_clock::now();
      run(count);
      ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / count;
      REQUIRE(cpu.Regs()[0] == 0);
      REQUIRE(cpu.Regs()[3] == (count / 2) * (value + (value ^ c.toggle)));
      REQUIRE(cpu.Regs()[7] == count);
      REQUIRE(cpu.Fpscr() == (value ^ c.toggle));
    }
    std::sort(samples.begin(), samples.end());
    std::printf("dispatch case=%s ns=%.3f iterations=%u layouts=%zu\n", c.name, samples[3], count, samples.size());
  }
}

TEST_CASE("A32 FPSCR mask benchmark" * doctest::skip()) {
  using namespace Dynarmic;
  Callbacks callbacks;
  ExclusiveMonitor monitor(1);
  A32::UserConfig config{&callbacks};
  config.enable_cycle_counting = false;
  config.global_monitor = &monitor;
  A32::Jit cpu(config);
  callbacks.a32 = &cpu;
  struct Case { const char* name; std::uint32_t instruction, mask; };
  constexpr Case cases[]{
      {"mode", 0xe2022503, 0x00c00000}, {"flush", 0xe2122403, 0x03000000},
      {"mixed", 0xe202240f, 0x0f000000}, {"flags", 0xe202209f, 0x0000009f}};
  constexpr unsigned count = 262147;
  constexpr unsigned value = 0x09c00012;
  for (const auto& c : cases) {
    std::array<double, 7> samples{};
    for (auto& ns : samples) {
      const auto pc = 0x1000u + 4 * static_cast<std::uint32_t>(callbacks.code.size());
      callbacks.code.insert(callbacks.code.end(), {
          0xeef12a10, c.instruction, 0xe0833002, // vmrs r2,fpscr / mask / add r3,r3,r2
          0xe3a02001, // mov r2,#1 so skipping VMRS on the next trip fails the checksum
          0xe2500001, 0x1afffff9, 0xef000001}); // subs r0,r0,#1 / bne loop / svc
      const auto run = [&](unsigned n) {
        cpu.ClearHalt();
        cpu.SetFpscr(value);
        cpu.SetCpsr(0x10);
        cpu.Regs()[0] = n;
        cpu.Regs()[3] = 0;
        cpu.Regs()[15] = pc;
        cpu.Run();
      };
      run(256);
      const auto start = std::chrono::steady_clock::now();
      run(count);
      ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / count;
      REQUIRE(cpu.Regs()[0] == 0);
      REQUIRE(cpu.Regs()[3] == count * (value & c.mask));
      REQUIRE(cpu.Fpscr() == value);
    }
    std::sort(samples.begin(), samples.end());
    std::printf("fpscr case=%s ns=%.3f iterations=%u layouts=%zu\n", c.name, samples[3], count, samples.size());
  }
}
