// SPDX-License-Identifier: GPL-3.0-or-later
#include <doctest/doctest.h>
#include "core/address_space.h"
#include "core/hle_runtime.h"
#include "core/linker.h"
#include "core/process.h"
#include "core/thread.h"
#include "cpu/native_a64.h"
#include "hle/libc/libc_parts.h"
#include "platform/thread_priority.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#if defined(__x86_64__) && defined(__GLIBC__)
#include <xmmintrin.h>
#endif
#include <span>
#include <string>
#include <vector>

using namespace venture;

namespace {
// Arguments are a pointer to two raw input values, the guest import and
// a repetition count. Reload the inputs before every call. Capture the
// guest FP status before returning through the host trampoline.
constexpr std::uint32_t loop64[] = {
    0xa9be53f3, 0xa9017bf5,             // save x19-x21 and LR
    0xaa0003f3, 0xaa0103f4, 0xaa0203f5, // x19 = inputs, x20 = import, x21 = count
    0x6d400660, 0xd63f0280,             // ldp d0,d1,[x19] / blr x20
    0x710006b5, 0x54ffffa1,             // subs w21,w21,#1 / b.ne loop
    0xd53b4422, 0xb9001262,             // mrs x2,fpsr / str w2,[x19,#16]
    0xd53b4401, 0xb9001661,             // mrs x1,fpcr / str w1,[x19,#20]
    0xa9417bf5, 0xa8c253f3, 0xd65f03c0};
constexpr std::uint32_t loop32[] = {
    0xe92d4070, 0xe1a04000, 0xe1a05001, 0xe1a06002, // save r4-r6 and LR, copy inputs
    0xe894000f, 0xe12fff35,                         // ldm r4,{r0-r3} / blx r5
    0xe2566001, 0x1afffffb,                         // subs r6,r6,#1 / bne loop
    0xeef12a10, 0xe5842010, 0xe8bd8070};            // vmrs r2,fpscr / str r2,[r4,#16] / pop

struct Data {
  std::uint64_t first, second;
  std::uint32_t status, control;
};
static_assert(offsetof(Data, status) == 16 && offsetof(Data, control) == 20);
} // namespace

TEST_CASE("libm sign operations through the guest ABI" * doctest::skip()) {
  const bool arm = process_config().isa() == GuestIsa::a32;
  auto& space = AddressSpace::get();
  space.initialize(process_config().isa());
  auto& thread = GuestThread::adopt_current();
  HleLibrary libm("libm.so");
  hle::libc::register_libm(libm);
  const auto handlers = hle::registered_functions();
  using Code = std::span<const std::uint32_t>;
  const auto pc = hle::code_stub(arm ? Code{loop32} : Code{loop64}, "sign benchmark");
  const auto address = space.allocate(4096, kProtRead | kProtWrite, "[libm signs]");
  REQUIRE(address);
  auto& data = *g2h<Data>(address);
  struct Operation { const char* name; bool single, copy, arm_only; };
  constexpr Operation ops[] = {
      {"fabsf", true, false, false}, {"copysignf", true, true, false},
      {"fabs", false, false, false}, {"copysign", false, true, false},
      {"fabsl", false, false, true}, {"copysignl", false, true, true}};
  for (const auto& [name, single, copy, arm_only] : ops) {
    if (arm_only && !arm) continue;
    CAPTURE(name);
    const auto fn = libm.find_symbol(name);
    REQUIRE(fn);
    // A return to host dispatch must fail the test even on a fast runner.
    CHECK(std::none_of(handlers.begin(), handlers.end(), [&](const auto& h) { return h.thunk == fn; }));
    const auto call = [&](unsigned count) {
      const std::uint64_t args[]{address, fn, count};
      const auto result = thread.call(pc, GuestCallArgs{args, {}});
      const auto bits = arm ? result.x0 | (result.x1 << 32) : result.v0.lo;
      return single ? std::uint64_t(std::uint32_t(bits)) : bits;
    };
    const auto set = [&](std::uint64_t x, std::uint64_t y) {
      data = {arm && single ? x | y << 32 : x, y, ~0u, ~0u};
    };
    constexpr std::uint64_t values32[]{0, 1, 0x007fffff, 0x00800000, 0x3f900000, 0x7f7fffff, 0x7f800000, 0x7fc12345, 0x7f812345};
    constexpr std::uint64_t values64[]{0, 1, 0x000fffffffffffff, 0x0010000000000000, 0x3ff2000000000000,
                                       0x7fefffffffffffff, 0x7ff0000000000000, 0x7ff8000000001234, 0x7ff0000000001234};
    const auto sign = std::uint64_t{1} << (single ? 31 : 63);
    for (unsigned mode : {0u, 1u << 22, 2u << 22, 3u << 22, 3u << 24}) {
      constexpr std::uint32_t flags = 2;
      thread.cpu().set_fpcr(mode | (arm ? flags : 0));
      if (!arm) thread.cpu().set_fpsr(flags);
      for (auto magnitude : (single ? std::span{values32} : std::span{values64})) {
        for (auto sx : {std::uint64_t{0}, sign}) for (auto sy : {std::uint64_t{0}, sign}) {
          // Include a nonzero source payload so copying bits beyond the sign fails.
          const auto source = single ? values32[8] : values64[8];
          set(magnitude | sx, sy | source);
          *thread.errno_location() = 77;
          const auto bits = call(1);
          CAPTURE(mode);
          CAPTURE(magnitude);
          CAPTURE(sx);
          CAPTURE(sy);
          REQUIRE(bits == (magnitude | (copy ? sy : 0)));
          REQUIRE((data.status & 0x9f) == flags);
          REQUIRE(((arm ? data.status : data.control) & 0x03c00000u) == mode);
          REQUIRE(*thread.errno_location() == 77);
        }
      }
    }
    thread.cpu().set_fpcr(0);
    thread.cpu().set_fpsr(0);
    const auto normal = single ? values32[4] : values64[4];
    set(normal | sign, 0);
    REQUIRE(call(256) == normal);
    constexpr unsigned count = 250000;
    const auto begin = std::chrono::steady_clock::now();
    const auto cpu = platform::thread_cpu_time_ns();
    const auto bits = call(count);
    const auto end = platform::thread_cpu_time_ns();
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    REQUIRE(bits == normal);
    std::printf("SIGN case=%s_%s ns=%.3f cpu_ns=%.3f\n", arm ? "a32" : "a64", name,
                std::chrono::duration<double, std::nano>(elapsed).count() / count, double(end - cpu) / count);
  }
  space.free(address);
}

TEST_CASE("libm ARM32 scaling through the guest ABI" * doctest::skip()) {
  if (process_config().isa() != GuestIsa::a32) return;
  auto& space = AddressSpace::get();
  space.initialize(GuestIsa::a32);
  auto& thread = GuestThread::adopt_current();
  HleLibrary libm("libm.so");
  hle::libc::register_libm(libm);
  const auto handlers = hle::registered_functions();
  const auto pc = hle::code_stub(loop32, "ARM32 scaling benchmark");
  const auto address = space.allocate(4096, kProtRead | kProtWrite, "[libm scale]");
  REQUIRE(address);
  auto& data = *g2h<Data>(address);
  using Bits = std::uint64_t;
  for (const char* symbol : {"ldexpf", "scalbnf", "ldexp", "scalbn", "ldexpl", "scalbnl"}) {
    const std::string name(symbol);
    CAPTURE(name);
    const bool single = name.ends_with('f');
    const auto host = std::find_if(handlers.rbegin(), handlers.rend(),
        [&](const auto& h) { return h.library == "libm.so" && h.name == name; });
    REQUIRE(host != handlers.rend());
    REQUIRE(host->a32);
    const auto fn = libm.find_symbol(name);
    REQUIRE(fn);
    CHECK(fn != host->thunk);
    const auto call = [&](GuestAddr target, unsigned count) -> Bits {
      const Bits args[]{address, target, count};
      const auto result = thread.call(pc, GuestCallArgs{args, {}});
      return single ? Bits(std::uint32_t(result.x0)) : result.x0 | (result.x1 << 32);
    };
    const auto set = [&](Bits x, int exponent, unsigned mode) {
      const Bits power = std::uint32_t(exponent);
      data = {single ? x | (power << 32) : x, power, ~0u, ~0u};
      thread.cpu().set_fpcr((mode << 22) | 2u);
      *thread.errno_location() = 77;
    };
    const int bias = single ? 127 : 1023;
    const Bits sign = Bits{1} << (single ? 31 : 63);
    const Bits unit = Bits{1} << (single ? 23 : 52);
    const Bits one = unit * bias;
    const Bits inf = unit * (2 * bias + 1);
    const std::array<Bits, 13> inputs{0, 1, unit - 1, unit, unit + 1, one, one + 1, inf - unit,
                                      inf - 1, inf, inf + 1, inf + unit / 2 + 7, sign - 1};
    for (unsigned mode = 0; mode < 16; ++mode) {
      const auto check = [&](Bits x, int e) {
        CAPTURE(x);
        CAPTURE(e);
        CAPTURE(mode);
        set(x, e, mode);
        const auto expected = call(host->thunk, 1);
        const auto status = data.status;
        const auto error = *thread.errno_location();
        set(x, e, mode);
        REQUIRE(call(fn, 1) == expected);
        REQUIRE(data.status == status);
        REQUIRE(*thread.errno_location() == error);
      };
      for (Bits x : inputs) {
        for (int e : {INT32_MIN, -2 * bias, 1 - 2 * bias, -bias, 1 - bias, -1, 0, 1,
                      bias, bias + 1, 2 * bias - 1, 2 * bias, INT32_MAX}) {
          check(x, e);
          check(x | sign, e);
        }
      }
      std::mt19937_64 random(137 + mode);
      for (unsigned i = 0; i < 64; ++i) {
        const auto x = random() & (sign | (sign - 1));
        check(x, int(random() % (4 * bias + 1)) - 2 * bias);
      }
    }
    const auto measure = [&](const char* label, Bits x, int e) {
      set(x, e, 0);
      const auto expected = call(host->thunk, 1);
      set(x, e, 0);
      REQUIRE(call(fn, 256) == expected);
      constexpr unsigned count = 160000;
      const auto begin = std::chrono::steady_clock::now();
      const auto cpu = platform::thread_cpu_time_ns();
      const auto value = call(fn, count);
      const auto end = platform::thread_cpu_time_ns();
      const auto elapsed = std::chrono::steady_clock::now() - begin;
      REQUIRE(value == expected);
      std::printf("SCALE32 case=%s_%s ns=%.3f cpu_ns=%.3f\n", symbol, label,
                  std::chrono::duration<double, std::nano>(elapsed).count() / count, double(end - cpu) / count);
    };
    measure("normal", one + 1, 7);
    measure("negative", sign | (one + 9), -5);
    measure("span", unit + 1, 2 * bias - 1);
    measure("zero", sign, INT32_MIN);
    measure("tiny", 1, bias);
    measure("overflow", inf - 1, 2);
    measure("underflow", unit + 1, -2);
    measure("nan", inf + 1, 10);
  }
  thread.cpu().set_fpcr(0);
  thread.cpu().set_fpsr(0);
  space.free(address);
}

TEST_CASE("libm floating environment through the guest ABI" * doctest::skip()) {
  const bool arm = process_config().isa() == GuestIsa::a32;
  auto& space = AddressSpace::get();
  space.initialize(process_config().isa());
  auto& thread = GuestThread::adopt_current();
  HleLibrary libm("libm.so");
  hle::libc::register_libm(libm);
  const auto handlers = hle::registered_functions();
  // ARM32 already loads r0. The A64 integer ABI takes the input in w0.
  auto ints64 = std::to_array(loop64);
  ints64[5] = 0xb9400260; // ldr w0,[x19]
  using Code = std::span<const std::uint32_t>;
  const auto pc = hle::code_stub(arm ? Code{loop32} : Code{ints64}, "libm environment benchmark");
  // Select alternating rounding modes from the counter, independent of
  // the caller-saved registers that the preceding call may have changed.
  auto alternating32 = std::to_array(loop32);
  alternating32[4] = 0xe2060001; // and r0,r6,#1
  ints64[5] = 0x120002a0; // and w0,w21,#1
  const auto flip = hle::code_stub(arm ? Code{alternating32} : Code{ints64}, "toggle rounding");
  const auto address = space.allocate(4096, kProtRead | kProtWrite, "[libm environment]");
  REQUIRE(address);
  auto& data = *g2h<Data>(address);
  enum Op { rounding, enabled, test, clear, raise, set, enable, disable };
  struct Operation { const char* name; Op op; };
  constexpr Operation ops[]{
      {"fegetround", rounding}, {"fegetexcept", enabled}, {"fetestexcept", test}, {"feclearexcept", clear},
      {"feraiseexcept", raise}, {"fesetround", set}, {"feenableexcept", enable}, {"fedisableexcept", disable}};
  // Arm permits exception trap enables to be read-as-zero/write-ignored.
  // Probe the native CPU without performing any arithmetic while traps are set.
  unsigned trap_mask = arm ? 0u : 0x9f00u;
#if VENTURE_NATIVE_A64
  if (guest_code_runs_natively()) {
    std::uint64_t saved, observed;
    asm volatile("mrs %0, fpcr\n\tmsr fpcr, %2\n\tmrs %1, fpcr\n\tmsr fpcr, %0"
                 : "=&r"(saved), "=&r"(observed) : "r"(std::uint64_t{0x9f00}));
    trap_mask &= static_cast<unsigned>(observed);
  }
#endif
  for (auto [name, op] : ops) {
    CAPTURE(name);
    const auto fn = libm.find_symbol(name);
    REQUIRE(fn);
    CHECK(std::none_of(handlers.begin(), handlers.end(), [&](const auto& h) { return h.thunk == fn; }));
    const auto run = [&](unsigned value, unsigned count, bool alternating = false) {
      data = {value, 0, ~0u, ~0u};
      const std::uint64_t args[]{address, fn, count};
      return std::uint32_t(thread.call(alternating ? flip : pc, GuestCallArgs{args, {}}).x0);
    };
    constexpr unsigned all = 0x9f;
    for (unsigned mode = 0; mode < 16; ++mode) {
      for (unsigned n : {0u, 1u, 2u, 3u, 4u, 0x80u, 0x9fu, 0x60u, 0x80000000u, ~0u}) {
        CAPTURE(mode);
        CAPTURE(n);
        // Include unrelated saturation and ARM32 comparison flags. ARM32
        // does not implement the trap enable bits in its FPSCR.
        unsigned status = (arm ? 0xa8000000u : 0x08000000u) | ((mode * 13) & all);
        unsigned control = (mode << 22) | (trap_mask & ((mode & 1) ? 0x8100u : 0x0600u));
        thread.cpu().set_fpcr(control | (arm ? status : 0));
        if (!arm) thread.cpu().set_fpsr(status);
        *thread.errno_location() = 77;
        const auto mask = n & all;
        unsigned expected = 0;
        switch (op) {
        case rounding: expected = mode & 3; break;
        case enabled: expected = (control >> 8) & all; break;
        case test: expected = status & mask; break;
        case clear: status &= ~mask; break;
        case raise: status |= mask; break;
        case set:
          if (n < 4) control = (control & ~(3u << 22)) | (n << 22);
          else expected = ~0u;
          break;
        case enable:
        case disable:
          expected = (control >> 8) & all;
          control = op == enable ? control | ((mask << 8) & trap_mask) : control & ~(mask << 8);
          break;
        }
        REQUIRE(run(n, 1) == expected);
        REQUIRE(data.status == (arm ? status | control : status));
        if (!arm) REQUIRE(data.control == control);
        REQUIRE(*thread.errno_location() == 77);
      }
    }
    thread.cpu().set_fpcr(arm ? 0x92u : 0);
    if (!arm) thread.cpu().set_fpsr(0x92);
    const unsigned arg = op == set ? 2 : 0x1f;
    for (bool alternating : {false, true}) {
      if (alternating && op != set) continue;
      const auto expected = run(arg, 256, alternating);
      constexpr unsigned count = 131072;
      const auto begin = std::chrono::steady_clock::now();
      const auto cpu = platform::thread_cpu_time_ns();
      const auto result = run(arg, count, alternating);
      const auto end = platform::thread_cpu_time_ns();
      const auto elapsed = std::chrono::steady_clock::now() - begin;
      REQUIRE(result == expected);
      if (op == set) {
        REQUIRE(((arm ? data.status : data.control) >> 22 & 3) == (alternating ? 1 : arg));
        REQUIRE((data.status & all) == 0x92);
      }
      std::printf("FENV case=%s_%s%s ns=%.3f cpu_ns=%.3f\n", arm ? "a32" : "a64", name, alternating ? "_toggle" : "",
                  std::chrono::duration<double, std::nano>(elapsed).count() / count, double(end - cpu) / count);
    }
  }
  thread.cpu().set_fpcr(0);
  thread.cpu().set_fpsr(0);
  space.free(address);
}

TEST_CASE("libm classification through the guest ABI" * doctest::skip()) {
  const bool arm = process_config().isa() == GuestIsa::a32;
  auto& space = AddressSpace::get();
  space.initialize(process_config().isa());
  auto& thread = GuestThread::adopt_current();
  HleLibrary libm("libm.so");
  hle::libc::register_libm(libm);
  const auto handlers = hle::registered_functions();
  using Code = std::span<const std::uint32_t>;
  const auto pc = hle::code_stub(arm ? Code{loop32} : Code{loop64}, "libm classification benchmark");
  const auto address = space.allocate(4096, kProtRead | kProtWrite, "[libm classification]");
  REQUIRE(address);
  auto& data = *g2h<Data>(address);
  enum Class { nan, infinite, finite };
  struct Operation { const char* name; bool single; Class kind; };
  constexpr Operation ops[]{
      {"isnanf", true, nan}, {"isnan", false, nan},
      {"isinff", true, infinite}, {"isinf", false, infinite},
      {"finitef", true, finite}, {"finite", false, finite},
      {"__isnanf", true, nan}, {"__isnan", false, nan},
      {"__isinff", true, infinite}, {"__isinf", false, infinite},
      {"__isfinitef", true, finite}, {"__isfinite", false, finite}};
  for (const auto& [name, single, kind] : ops) {
    CAPTURE(name);
    const auto fn = libm.find_symbol(name);
    REQUIRE(fn);
    const auto host = std::find_if(handlers.rbegin(), handlers.rend(),
        [&](const auto& h) { return h.library == "libm.so" && h.name == name; });
    REQUIRE(host != handlers.rend());
    if (arm) REQUIRE(host->a32 != nullptr);
    CHECK(fn != host->thunk);
    const auto call = [&](GuestAddr target, unsigned count) {
      const std::uint64_t args[]{address, target, count};
      return std::uint32_t(thread.call(pc, GuestCallArgs{args, {}}).x0);
    };
    const auto sign = std::uint64_t{1} << (single ? 31 : 63);
    const auto inf = single ? 0x7f800000ull : 0x7ff0000000000000ull;
    const auto minimum = single ? 0x00800000ull : 0x0010000000000000ull;
    const auto normal = single ? 0x3f900000ull : 0x3ff2000000000000ull;
    const std::uint64_t values[]{0, 1, minimum - 1, minimum, normal, inf - 1, inf, inf + 1,
                                 inf + (minimum >> 2), inf + (minimum >> 1), sign - 1};
    for (auto mode : {0u, 1u << 22, 2u << 22, 3u << 22, 3u << 24}) {
      constexpr unsigned flags = 2;
      thread.cpu().set_fpcr(mode | (arm ? flags : 0));
      if (!arm) thread.cpu().set_fpsr(flags);
      for (auto magnitude : values) for (auto s : {std::uint64_t{0}, sign}) {
        CAPTURE(mode);
        CAPTURE(magnitude);
        CAPTURE(s);
        data = {magnitude | s, 0, ~0u, ~0u};
        *thread.errno_location() = 77;
        const auto expected = kind == nan ? magnitude > inf : kind == infinite ? magnitude == inf : magnitude < inf;
        // Some host functions signal invalid on a signaling NaN, others
        // perform a pure bit test. Compare with this exact import.
        REQUIRE(call(host->thunk, 1) == std::uint32_t(expected));
        const auto status = data.status;
        const auto value = call(fn, 1);
        REQUIRE(data.status == status);
        REQUIRE(value == std::uint32_t(expected));
        REQUIRE(((arm ? data.status : data.control) & 0x03c00000u) == mode);
        REQUIRE(*thread.errno_location() == 77);
      }
    }
    thread.cpu().set_fpcr(0);
    thread.cpu().set_fpsr(0);
    const auto time = [&](const char* label, std::uint64_t input, bool expected) {
      data = {input | sign, 0, ~0u, ~0u};
      REQUIRE(call(fn, 256) == expected);
      constexpr unsigned count = 200000;
      const auto begin = std::chrono::steady_clock::now();
      const auto cpu = platform::thread_cpu_time_ns();
      const auto value = call(fn, count);
      const auto end = platform::thread_cpu_time_ns();
      const auto elapsed = std::chrono::steady_clock::now() - begin;
      REQUIRE(value == expected);
      std::printf("CLASS case=%s_%s_%s ns=%.3f cpu_ns=%.3f\n", arm ? "a32" : "a64", name, label,
                  std::chrono::duration<double, std::nano>(elapsed).count() / count, double(end - cpu) / count);
    };
    time("normal", normal, kind == finite);
    if (!arm && name[0] != '_') {
      time("quiet", inf + (minimum >> 1), kind == nan);
      time("signaling", inf + 1, kind == nan);
    }
  }
  space.free(address);
}

TEST_CASE("libm min and max through the guest ABI" * doctest::skip()) {
  const bool arm = process_config().isa() == GuestIsa::a32;
  auto& space = AddressSpace::get();
  space.initialize(process_config().isa());
  auto& thread = GuestThread::adopt_current();
  HleLibrary libm("libm.so");
  hle::libc::register_libm(libm);
  const auto handlers = hle::registered_functions();
  using Code = std::span<const std::uint32_t>;
  const auto pc = hle::code_stub(arm ? Code{loop32} : Code{loop64}, "minmax benchmark");
  const auto address = space.allocate(4096, kProtRead | kProtWrite, "[libm minmax]");
  REQUIRE(address);
  auto& data = *g2h<Data>(address);
  using Bits = std::uint64_t;
  for (const char* symbol : {"fminf", "fmaxf", "fmin", "fmax", "fminl", "fmaxl"}) {
    const std::string name(symbol);
    if (name.ends_with('l') && !arm) continue;
    CAPTURE(name);
    const bool single = name.ends_with('f');
    const auto host = std::find_if(handlers.rbegin(), handlers.rend(),
        [&](const auto& h) { return h.library == "libm.so" && h.name == name; });
    REQUIRE(host != handlers.rend());
    if (arm) REQUIRE(host->a32);
    const auto fn = libm.find_symbol(name);
    REQUIRE(fn);
    CHECK(fn != host->thunk);
    const auto call = [&](GuestAddr target, unsigned count) {
      const Bits args[]{address, target, count};
      const auto result = thread.call(pc, GuestCallArgs{args, {}});
      const auto bits = arm ? result.x0 | (result.x1 << 32) : result.v0.lo;
      return single ? Bits(std::uint32_t(bits)) : bits;
    };
    const auto set = [&](Bits x, Bits y, unsigned mode) {
      data = {arm && single ? x | (y << 32) : x, y, ~0u, ~0u};
      // Start both calls with identical sticky flags, even after a signaling NaN.
      thread.cpu().set_fpcr(mode | (arm ? 2u : 0u));
      if (!arm) thread.cpu().set_fpsr(2u);
      *thread.errno_location() = 77;
    };
    const Bits sign = Bits{1} << (single ? 31 : 63);
    const Bits min = single ? 0x00800000ull : 0x0010000000000000ull;
    const Bits one = single ? 0x3f800000ull : 0x3ff0000000000000ull;
    const Bits inf = single ? 0x7f800000ull : 0x7ff0000000000000ull;
    std::vector<Bits> inputs{0, 1, min - 1, min, one, one + 1, inf - 1, inf, inf + 1,
                             inf + min / 2 - 1, inf + min / 2, inf + min / 2 + 9, sign - 1};
    const auto positives = inputs.size();
    for (unsigned i = 0; i < positives; ++i) inputs.push_back(inputs[i] | sign);
    for (unsigned mode = 0; mode < 16; ++mode) {
      const auto check = [&](Bits x, Bits y) {
        CAPTURE(mode);
        CAPTURE(x);
        CAPTURE(y);
        set(x, y, mode << 22);
        const auto expected = call(host->thunk, 1);
        const auto status = data.status;
        const auto control = data.control;
        const auto error = *thread.errno_location();
        set(x, y, mode << 22);
        REQUIRE(call(fn, 1) == expected);
        REQUIRE(data.status == status);
        REQUIRE(data.control == control);
        REQUIRE(*thread.errno_location() == error);
      };
      for (auto x : inputs) for (auto y : inputs) check(x, y);
      std::mt19937_64 random(307);
      for (unsigned i = 0; i < 48; ++i) {
        const Bits x = random(), y = random();
        check(x & (sign | (sign - 1)), y & (sign | (sign - 1)));
      }
    }
    const auto measure = [&](const char* label, Bits x, Bits y) {
      set(x, y, 0);
      const auto expected = call(host->thunk, 1);
      REQUIRE(call(fn, 256) == expected);
      constexpr unsigned count = 160000;
      const auto begin = std::chrono::steady_clock::now();
      const auto cpu = platform::thread_cpu_time_ns();
      const auto value = call(fn, count);
      const auto end = platform::thread_cpu_time_ns();
      const auto elapsed = std::chrono::steady_clock::now() - begin;
      REQUIRE(value == expected);
      std::printf("MINMAX case=%s_%s_%s ns=%.3f cpu_ns=%.3f\n", arm ? "a32" : "a64", symbol, label,
                  std::chrono::duration<double, std::nano>(elapsed).count() / count, double(end - cpu) / count);
    };
    measure("finite", one + 1, one);
    measure("negative", sign | (one + min), sign | one);
    measure("left_zero", 0, one);
    measure("right_zero", sign | one, 0);
    measure("tie", sign, 0);
    measure("nan", inf + min / 2 + 9, one);
    measure("infinity", inf, sign | one);
    measure("opposite_inf", inf | sign, inf);
    measure("nan_zero", inf + min / 2 + 9, 0);
    measure("zero_nan", sign, inf + min / 2 + 9);
    measure("nan_pair", inf + min / 2 + 9, inf + min / 2 + 9);
    // Different quiet NaN payloads require the host's selection rule.
    measure("nan_payloads", inf + min / 2 + 9, inf + min / 2 + 17);
    measure("snan", inf + 1, one);
    measure("right_snan", sign | one, inf + min / 2 - 1);
    measure("tiny", 1, one);
    measure("tiny_zero", sign | 1, 0);
  }
  thread.cpu().set_fpcr(0);
  thread.cpu().set_fpsr(0);
  space.free(address);
}

TEST_CASE("libm integer rounding through the guest ABI" * doctest::skip()) {
  const bool arm = process_config().isa() == GuestIsa::a32;
  auto& space = AddressSpace::get();
  space.initialize(process_config().isa());
  auto& thread = GuestThread::adopt_current();
  HleLibrary libm("libm.so");
  hle::libc::register_libm(libm);
  const auto handlers = hle::registered_functions();
  using Code = std::span<const std::uint32_t>;
  const auto pc = hle::code_stub(arm ? Code{loop32} : Code{loop64}, "integer rounding benchmark");
  const auto address = space.allocate(4096, kProtRead | kProtWrite, "[libm integer rounding]");
  REQUIRE(address);
  auto& data = *g2h<Data>(address);
  using Bits = std::uint64_t;
  for (const char* symbol : {"lrint", "lrintf", "llrint", "llrintf", "lround", "lroundf", "llround", "llroundf"}) {
    const std::string name(symbol);
    CAPTURE(name);
    const bool single = name.ends_with('f');
    const bool wide = name.starts_with("ll");
    const auto host = std::find_if(handlers.rbegin(), handlers.rend(),
        [&](const auto& h) { return h.library == "libm.so" && h.name == name; });
    REQUIRE(host != handlers.rend());
    if (arm) REQUIRE(host->a32);
    const auto fn = libm.find_symbol(name);
    REQUIRE(fn);
    const auto call = [&](GuestAddr target, unsigned count) -> Bits {
      const Bits args[]{address, target, count};
      const auto result = thread.call(pc, GuestCallArgs{args, {}});
      if (!arm) return result.x0;
      return Bits(std::uint32_t(result.x0)) | (wide ? (Bits(result.x1) << 32) : 0);
    };
    const auto set = [&](Bits x, unsigned mode) {
      data = {x, 0, ~0u, ~0u};
      thread.cpu().set_fpcr(mode | (arm ? 2u : 0u));
      if (!arm) thread.cpu().set_fpsr(2u);
      *thread.errno_location() = 77;
    };
    const Bits sign = Bits{1} << (single ? 31 : 63);
    const Bits unit = Bits{1} << (single ? 23 : 52);
    const Bits one = (single ? 127 : 1023) * unit;
    const Bits half = one - unit;
    const Bits tie = one + unit + unit / 4; // 2.5
    const Bits inf = single ? 0x7f800000ull : 0x7ff0000000000000ull;
    std::vector<Bits> values{0, 1, unit - 1, unit, half - 1, half, half + 1, one - 1, one, one + 1,
                             tie - 1, tie, tie + 1, inf - 1, inf, inf + 1, inf + unit / 2, sign - 1};
    for (unsigned e : {23u, 30u, 31u, 32u, 52u, 63u}) {
      const auto limit = one + unit * e;
      values.insert(values.end(), {limit - 1, limit, limit + 1});
    }
    std::mt19937_64 random(948);
    for (unsigned i = 0; i < 48; ++i) values.push_back(random() & (sign - 1));
    for (unsigned mode = 0; mode < 16; ++mode) {
      for (Bits magnitude : values) for (auto s : {Bits{0}, sign}) {
        const auto x = magnitude | s;
        CAPTURE(mode);
        CAPTURE(x);
        set(x, mode << 22);
        const auto expected = call(host->thunk, 1);
        const auto status = data.status;
        const auto control = data.control;
        const auto error = *thread.errno_location();
#if defined(__x86_64__) && defined(__GLIBC__)
        // The A32 fallback sees the caller's DAZ bit and guest rounding.
        // Check against the SSE result independently of the chosen thunk.
        if (arm && magnitude > 0 && magnitude < unit) {
          const bool inexact = name.find("rint") != std::string::npos && !(_mm_getcsr() & 0x40u);
          const int integer = !inexact ? 0 : s ? -int(mode % 4 == 2) : int(mode % 4 == 1);
          REQUIRE(expected == (wide ? Bits(integer) : std::uint32_t(integer)));
          REQUIRE((status & 0x1fu) == (inexact ? 18u : 2u));
          REQUIRE(error == 77);
        }
        if (arm && magnitude >= one + 63 * unit) {
          const bool valid = s && magnitude == one + 63 * unit;
          REQUIRE(expected == (wide ? Bits{1} << 63 : 0xffffffffu));
          REQUIRE((status & 0x1fu) == (valid ? 2u : 3u));
          REQUIRE(error == (wide ? 77 : 75));
        }
#endif
        set(x, mode << 22);
        REQUIRE(call(fn, 1) == expected);
        REQUIRE(data.status == status);
        REQUIRE(data.control == control);
        REQUIRE(*thread.errno_location() == error);
      }
    }
    const auto measure = [&](const char* label, Bits x) {
      set(x, 0);
      const auto expected = call(host->thunk, 1);
      set(x, 0);
      REQUIRE(call(fn, 256) == expected);
      constexpr unsigned count = 100000;
      const auto begin = std::chrono::steady_clock::now();
      const auto cpu = platform::thread_cpu_time_ns();
      const auto value = call(fn, count);
      const auto end = platform::thread_cpu_time_ns();
      const auto elapsed = std::chrono::steady_clock::now() - begin;
      REQUIRE(value == expected);
      std::printf("IROUND case=%s_%s_%s ns=%.3f cpu_ns=%.3f guest=%d\n", arm ? "a32" : "a64", symbol, label,
                  std::chrono::duration<double, std::nano>(elapsed).count() / count, double(end - cpu) / count,
                  int(fn != host->thunk));
    };
    measure("normal", one + unit / 4);
    measure("integer", one + 4 * unit);
    measure("tie", sign | tie);
    measure("zero", sign);
    measure("tiny", 1);
    measure("large", one + 32 * unit);
    measure("nan", inf + unit / 2 + 7);
  }
  thread.cpu().set_fpcr(0);
  thread.cpu().set_fpsr(0);
  space.free(address);
}

static void check_unary(std::span<const char* const> ops) {
  const bool arm = process_config().isa() == GuestIsa::a32;
  auto& space = AddressSpace::get();
  space.initialize(process_config().isa());
  auto& thread = GuestThread::adopt_current();
  HleLibrary libm("libm.so");
  hle::libc::register_libm(libm);
  const auto handlers = hle::registered_functions();
  using Code = std::span<const std::uint32_t>;
  const auto pc = hle::code_stub(arm ? Code{loop32} : Code{loop64}, "libm unary benchmark");
  const auto address = space.allocate(4096, kProtRead | kProtWrite, "[libm unary]");
  REQUIRE(address);
  auto& data = *g2h<Data>(address);
  for (const char* op : ops) for (const char* suffix : {"f", "", "l"}) {
    if (*suffix == 'l' && !arm) continue;
    const bool single = *suffix == 'f';
    const auto name = std::string(op) + suffix;
    const bool root = name.starts_with("sqrt");
    CAPTURE(name);
    const auto host = std::find_if(handlers.rbegin(), handlers.rend(),
        [&](const auto& h) { return h.library == "libm.so" && h.name == name; });
    REQUIRE(host != handlers.rend());
    if (arm) REQUIRE(host->a32);
    const auto fn = libm.find_symbol(name);
    REQUIRE(fn);
#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
    const bool software = !root && !__builtin_cpu_supports("sse4.1") && (!arm || name == "floorf");
    CHECK((fn == host->thunk) == software);
#else
    CHECK(fn != host->thunk);
#endif
    const auto call = [&](GuestAddr target, unsigned count) {
      const std::uint64_t args[]{address, target, count};
      const auto result = thread.call(pc, GuestCallArgs{args, {}});
      const auto bits = arm ? result.x0 | (result.x1 << 32) : result.v0.lo;
      return single ? std::uint64_t(std::uint32_t(bits)) : bits;
    };
    const auto sign = std::uint64_t{1} << (single ? 31 : 63);
    const auto inf = single ? 0x7f800000ull : 0x7ff0000000000000ull;
    const auto minimum = single ? 0x00800000ull : 0x0010000000000000ull;
    const auto half = single ? 0x3f000000ull : 0x3fe0000000000000ull;
    const auto one = half + minimum;
    const auto normal = one + minimum / 2;
    const auto large = single ? 0x4b000000ull : 0x4330000000000000ull;
    std::vector<std::uint64_t> values{0, 1, minimum - 1, minimum, half - 1, half, half + 1, one - 1, one, one + 1,
        normal, one + minimum, one + minimum + minimum / 4, large - 1, large, inf - 1, inf,
        inf + 1, inf + (minimum >> 2), inf + (minimum >> 1) + 9, sign - 1};
    if (root) {
      std::mt19937_64 random(947);
      for (unsigned i = 0; i < 96; ++i) {
        values.push_back(random() & (minimum - 1)); // subnormal
        values.push_back(random() & (sign - 1));
      }
      for (std::uint64_t bit = 1; bit < minimum; bit <<= 1) values.push_back(bit);
    }
    for (unsigned modes = 0; modes < 16; ++modes) {
      const auto mode = modes << 22; // rounding, FZ and DN
      constexpr unsigned flags = 2;
      thread.cpu().set_fpcr(mode | (arm ? flags : 0));
      if (!arm) thread.cpu().set_fpsr(flags);
      for (auto magnitude : values) for (auto s : {std::uint64_t{0}, sign}) {
        CAPTURE(mode);
        CAPTURE(magnitude);
        CAPTURE(s);
        data = {magnitude | s, 0, ~0u, ~0u};
        *thread.errno_location() = 77;
        const auto expected = call(host->thunk, 1);
        const auto status = data.status;
        const auto control = data.control;
        const auto error = *thread.errno_location();
        data.status = data.control = ~0u;
        *thread.errno_location() = 77;
        REQUIRE(call(fn, 1) == expected);
        REQUIRE(data.status == status);
        REQUIRE(data.control == control);
        REQUIRE(*thread.errno_location() == error);
      }
    }
    thread.cpu().set_fpcr(0);
    thread.cpu().set_fpsr(0);
    const auto time = [&](const char* label, std::uint64_t input) {
      data = {input, 0, ~0u, ~0u};
      const auto expected = call(host->thunk, 1);
      REQUIRE(call(fn, 256) == expected);
      constexpr unsigned count = 200000;
      const auto begin = std::chrono::steady_clock::now();
      const auto cpu = platform::thread_cpu_time_ns();
      const auto value = call(fn, count);
      const auto end = platform::thread_cpu_time_ns();
      const auto elapsed = std::chrono::steady_clock::now() - begin;
      REQUIRE(value == expected);
      std::printf("ROUND case=%s_%s_%s ns=%.3f cpu_ns=%.3f\n", arm ? "a32" : "a64", name.c_str(), label,
                  std::chrono::duration<double, std::nano>(elapsed).count() / count, double(end - cpu) / count);
    };
    time("normal", normal);
    time("zero", sign);
    const bool away = name.starts_with("round");
    if (away) {
      time("negative_tie", sign | (one + minimum + minimum / 4));
      time("below_half", half - 1);
    }
    if (root) {
      time("exact", one + 2 * minimum);
      time("tiny", minimum - 1);
      time("negative", sign | normal);
      time("negative_inf", sign | inf);
      time("negative_nan", sign | inf | (minimum >> 1) | 9);
    }
    if (name == "floor" || name == "floorf" || away || root) {
      time("subnormal", 1 | sign);
      time("infinity", inf);
      time("quiet", inf + (minimum >> 1) + 9);
      time("signaling", inf + 1);
    }
    if (name == "floor" || name == "floorf" || name == "ceil" || away || root) {
      thread.cpu().set_fpcr(3u << 24);
      if (root) {
        time("fz_tiny", minimum - 1);
        time("fz_negative", sign | normal);
        time("fz_negative_nan", sign | inf | (minimum >> 1) | 9);
      }
      time("fz_normal", normal);
      time("fz_zero", sign);
      time("fz_subnormal", 1 | sign);
      time("fz_infinity", inf);
      time("fz_quiet", inf + (minimum >> 1) + 9);
      time("fz_signaling", inf + 1);
      thread.cpu().set_fpcr(0);
    }
  }
  space.free(address);
}

TEST_CASE("libm rounding through the guest ABI" * doctest::skip()) {
  constexpr const char* ops[]{"floor", "ceil", "trunc", "nearbyint", "rint", "round"};
  check_unary(ops);
}

TEST_CASE("libm square roots through the guest ABI" * doctest::skip()) {
  constexpr const char* ops[]{"sqrt"};
  check_unary(ops);
}
