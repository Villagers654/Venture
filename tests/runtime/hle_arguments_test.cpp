// SPDX-License-Identifier: GPL-3.0-or-later
#include <doctest/doctest.h>

#include "fake_cpu.h"
#include "core/address_space.h"
#include "core/hle_runtime.h"
#include "core/process.h"
#include "core/thread_runtime.h"

#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>

using namespace venture;

namespace {
std::uint64_t increment(std::uint64_t value) { return value + 1; }
float increment_s(float value) { return value + 1.0f; }
double add(double a, double b) { return a + b; }
double sum(double a, double b, double c, double d, double e, double f, double g, double h, double i) {
  return a + b + c + d + e + f + g + h + i;
}

void inspect(hle::CallContext& ctx) {
  hle::ArgCursor args(ctx);
  const auto first = args.next_quad();
  const auto value = ctx.cpu().v(0);
  if (first.lo != value.lo || first.hi != value.hi || first.hi != ~std::uint64_t{} ||
      ctx.sp() != ctx.cpu().sp() || ctx.stack_word(0) != std::bit_cast<std::uint64_t>(1.0))
    throw std::logic_error("guest call register mismatch");
  ctx.return_d(std::bit_cast<double>(first.lo));
}

// A64 guest function (initial bits, import thunk, count). Start V0 with a
// dirty high lane, put 1.0 in D1-D7 and a ninth double on the stack. Feed
// each result back into the next invocation. Include both halves of Q0 in
// the final result to detect stale upper bits after scalar writes.
constexpr std::uint32_t loop[]{
    0xa9be53f3, 0xa9017bf5, 0xd10043ff, // Save X19-X21, LR and reserve one stack argument.
    0xaa0103f4, 0xaa0203f5,             // MOV X20, X1 / MOV X21, X2
    0x4f07e7e0, 0x4e081c00,             // MOVI V0.16B, #255 / INS V0.D[0], X0
    0x1e6e1001, 0x1e6e1002, 0x1e6e1003, 0x1e6e1004,
    0x1e6e1005, 0x1e6e1006, 0x1e6e1007, 0xfd0003e1, // STR D1, [SP]
    0xd63f0280, 0xf10006b5, 0x54ffffc1, // BLR X20 / SUBS X21, X21, #1 / B.NE -8
    0x4e083c00, 0x4e183c01, 0xaa010000, // UMOV both lanes / ORR X0, X0, X1
    0x910043ff, 0xa9417bf5, 0xa8c253f3, 0xd65f03c0}; // Restore and return.
} // namespace

TEST_CASE("HLE A64 register, vector and stack arguments through guest thunks") {
  auto& space = AddressSpace::get();
  space.initialize(process_config().isa());
  GuestThread thread(61362);
  thread.attach_to_current_host_thread();
  const auto pc = space.allocate(4096, kProtRead | kProtWrite, "[hle-arguments]");
  REQUIRE(pc);
  constexpr unsigned stride = 128;
  static_assert(sizeof(loop) <= stride);
  std::memcpy(g2h(pc), loop, sizeof(loop));
  auto integer = std::to_array(loop);
  integer[18] = integer[19] = integer[20] = 0xd503201f; // Return X0 unchanged.
  std::memcpy(g2h(pc + stride), integer.data(), sizeof(loop));
  REQUIRE(space.protect(pc, 4096, kProtRead | kProtExec) == 0);

  using enum hle::Execution;
  const auto add_import = [&](const char* name, hle::Handler handler, hle::Execution mode) {
    return hle::thunk_address(hle::register_function("libtest.so", name, handler, nullptr, mode));
  };
  const auto inspect_thunk = add_import("inspect", inspect, InJitFp);
  for (const std::uint64_t pattern : {0x8000000000000000ull, 0x7ff80000deadbeefull, 1ull})
    CHECK(thread.call(pc, {pattern, inspect_thunk, 1}) == pattern);

  constexpr unsigned iterations = 500000;
  const auto timed = [&](const char* name, hle::Handler fn, hle::Execution mode, std::uint64_t start,
                         std::uint64_t expected) {
    const auto thunk = add_import(name, fn, mode);
    const auto entry = mode == InJit ? pc + stride : pc;
    thread.call(entry, {start, thunk, 256});
    const auto begin = std::chrono::steady_clock::now();
    const auto actual = thread.call(entry, {start, thunk, iterations});
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - begin).count();
    CHECK(actual == expected);
    CHECK(thread.host_call.load() == 0);
    std::printf("arguments case=%s iterations=%u ns=%.3f\n", name, iterations, ns / iterations);
  };
  timed("integer", hle::wrap<increment>(), InJit, 1, iterations + 1);
  timed("float", hle::wrap<increment_s>(), InJitGuestFp, 0xffffffff3f800000ull,
        std::bit_cast<std::uint32_t>(float(iterations + 1)));
  timed("double", hle::wrap<add>(), InJitGuestFp, std::bit_cast<std::uint64_t>(1.0),
        std::bit_cast<std::uint64_t>(double(iterations + 1)));
  timed("stack", hle::wrap<sum>(), InJitFp, 0, std::bit_cast<std::uint64_t>(double(iterations * 8)));
  space.free(pc);
}

TEST_CASE("A64 HLE borrows only the matching register file") {
  struct BoundCpu : test::FakeCpu {
    using Cpu::bind_hle_a64;
  } cpu;
  hle::FunctionInfo info{};
  std::array<std::uint64_t, 64> vectors{};
  std::uint64_t sp = 32;
  cpu.bind_hle_a64(cpu.xs.data(), sp, vectors);
  cpu.vs[0] = {0x1234, 0x5678};
  cpu.set_sp(16);
  vectors[0] = 0x7ff80000deadbeefull;
  vectors[1] = ~0ull;
  vectors[62] = 0x8000000000000000ull;
  hle::CallContext ctx(cpu, info, hle::Registers(cpu.xs.data()));
  CHECK(ctx.sp() == 32);
  sp = 48;
  CHECK(ctx.sp() == 48);
  CHECK(std::bit_cast<std::uint64_t>(ctx.d(31)) == vectors[62]);
  hle::ArgCursor args(ctx);
  const auto q = args.next_quad();
  CHECK(q.lo == vectors[0]);
  CHECK(q.hi == vectors[1]);
  ctx.return_s(-0.0f);
  CHECK(vectors[0] == 0x80000000);
  CHECK(vectors[1] == 0);
  CHECK(cpu.vs[0].lo == 0x1234);
  CHECK(cpu.vs[0].hi == 0x5678);

  std::array<std::uint64_t, 31> other{};
  std::array<std::uint32_t, 16> arm{};
  arm[13] = 64;
  for (auto regs : {hle::Registers{}, hle::Registers(other.data()), hle::Registers(arm.data())}) {
    hle::CallContext fallback(cpu, info, regs);
    CHECK(fallback.sp() == (regs.a32() ? 64 : 16));
    CHECK(std::bit_cast<std::uint32_t>(fallback.s(0)) == std::uint32_t(cpu.vs[0].lo));
    fallback.return_d(1.0);
    CHECK(cpu.vs[0].lo == std::bit_cast<std::uint64_t>(1.0));
    CHECK(cpu.vs[0].hi == 0);
    CHECK(vectors[0] == 0x80000000);
  }
}
