// SPDX-License-Identifier: GPL-3.0-or-later
#include <doctest/doctest.h>

#include "common/environment.h"
#include "core/address_space.h"
#include "core/hle_runtime.h"
#include "core/process.h"
#include "core/shutdown_trace.h"
#include "core/startup_diagnostics.h"
#include "core/thread_runtime.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <span>
#include <stdexcept>
#include <thread>

using namespace venture;

namespace {
void increment(hle::CallContext& ctx) { ctx.return_x(ctx.x(0) + 1); }

// Use existing int(int) ABI descriptors for these isolated test imports.
// The A32 registry deliberately rejects untyped register-level handlers.
hle::FunctionId add_import(const char* symbol, hle::Handler handler, hle::TryHandler attempt = nullptr) {
  if (process_config().isa() == GuestIsa::a32) hle::a32::register_adapter("libc.so", symbol, handler);
  return hle::register_function("libc.so", symbol, handler, nullptr, hle::Execution::InJit, attempt);
}

template <typename F>
auto measure(const char* name, unsigned iterations, F&& fn) {
  const auto start = std::chrono::steady_clock::now();
  const auto result = fn();
  const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
  std::printf("HLE %s iterations=%u ns_per_call=%.3f\n", name, iterations, ns / iterations);
  return result;
}
} // namespace

TEST_CASE("HLE dispatch through a registered import and a guest call loop") {
  auto& space = AddressSpace::get();
  const bool arm = process_config().isa() == GuestIsa::a32;
  space.initialize(process_config().isa());
  GuestThread thread(61360);
  thread.attach_to_current_host_thread();
  const auto id = add_import("abs", increment);
  const auto& info = hle::function(id);
  std::array<std::uint64_t, 31> regs{};
  std::array<std::uint32_t, 16> regs32{};
  const hle::Registers borrowed = arm ? hle::Registers(regs32.data()) : hle::Registers(regs.data());
  constexpr unsigned iterations = 500000;
  REQUIRE(hle::dispatch_registered_in_jit(thread, info, borrowed));
  const auto before = thread.cpu_exits;
  const auto result = measure("registered", iterations, [&] {
    for (unsigned i = 0; i < iterations; ++i)
      if (!hle::dispatch_registered_in_jit(thread, info, borrowed)) return std::uint64_t{};
    return arm ? regs32[0] : regs[0];
  });
  CHECK(result == iterations + 1);
  CHECK(thread.cpu_exits == before + iterations);
  CHECK(thread.host_call.load() == 0);

  // Guest function (value, thunk, count). Call the real registered stub
  // repeatedly and feed its result back as the next first argument.
  constexpr std::uint32_t loop64[]{
      0xa9be53f3, 0xa9017bf5,  // STP X19, X20, [SP, #-32]! / STP X21, LR, [SP, #16]
      0xaa0103f4, 0xaa0203f5,  // MOV X20, X1 / MOV X21, X2
      0xd63f0280, 0xf10006b5, 0x54ffffc1,  // BLR X20 / SUBS X21, X21, #1 / B.NE -8
      0xa9417bf5, 0xa8c253f3, 0xd65f03c0};  // LDP X21, LR / LDP X19, X20 / RET
  constexpr std::uint32_t loop32[]{
      0xe92d4070, 0xe1a04001, 0xe1a05002,  // PUSH {R4-R6, LR} / MOV R4, R1 / MOV R5, R2
      0xe12fff34, 0xe2555001, 0x1afffffc,  // BLX R4 / SUBS R5, R5, #1 / BNE -16
      0xe8bd8070};                        // POP {R4-R6, PC}
  using Code = std::span<const std::uint32_t>;
  const auto loop = arm ? Code(loop32) : Code(loop64);
  const auto pc = space.allocate(4096, kProtRead | kProtWrite, "[hle-loop]");
  REQUIRE(pc);
  std::memcpy(g2h(pc), loop.data(), loop.size_bytes());
  REQUIRE(space.protect(pc, 4096, kProtRead | kProtExec) == 0);
  REQUIRE(thread.call(pc, {1, info.thunk, 256}) == 257);
  const auto sum = measure("guest", iterations, [&] { return thread.call(pc, {1, info.thunk, iterations}); });
  CHECK(sum == iterations + 1);
  CHECK(thread.host_call.load() == 0);
  space.free(pc);
}

TEST_CASE("Import working sets execute one return per call site") {
  const bool arm = process_config().isa() == GuestIsa::a32;
  auto& space = AddressSpace::get();
  space.initialize(process_config().isa());
  GuestThread thread(61362);
  thread.attach_to_current_host_thread();
  for (unsigned imports : {16u, 256u}) {
    CAPTURE(imports);
    const auto table = space.allocate(4096, kProtRead | kProtWrite, "[import-table]");
    const auto pc = space.allocate(4096, kProtRead | kProtWrite, "[import-loop]");
    REQUIRE(table);
    REQUIRE(pc);
    auto* out = g2h<std::uint32_t>(pc);
    if (arm) {
      *out++ = 0xe92d4070; // push {r4-r6,lr}
      *out++ = 0xe1a04001; // mov r4,r1
      *out++ = 0xe1a05002; // mov r5,r2
      const auto* begin = out;
      for (unsigned i = 0; i < imports; ++i) {
        const auto entry = hle::thunk_address(add_import("toupper", increment));
        REQUIRE(entry == std::uint32_t(entry));
        g2h<std::uint32_t>(table)[i] = std::uint32_t(entry);
        *out++ = 0xe5946000 | (i * 4); // ldr r6,[r4,#i*4]
        *out++ = 0xe12fff36;           // blx r6
      }
      *out++ = 0xe2555001; // subs r5,r5,#1
      const auto offset = std::uint32_t(begin - out - 2) & 0xffffff;
      *out++ = 0x1a000000 | offset; // bne begin
      *out++ = 0xe8bd8070;          // pop {r4-r6,pc}
    } else {
      *out++ = 0xa9be53f3; // stp x19,x20,[sp,#-32]!
      *out++ = 0xa9017bf5; // stp x21,lr,[sp,#16]
      *out++ = 0xaa0103f4; // mov x20,x1
      *out++ = 0xaa0203f5; // mov x21,x2
      const auto* begin = out;
      for (unsigned i = 0; i < imports; ++i) {
        g2h<GuestAddr>(table)[i] = hle::thunk_address(add_import("toupper", increment));
        *out++ = 0xf9400289 | (i << 10); // ldr x9,[x20,#i*8]
        *out++ = 0xd63f0120;             // blr x9
      }
      *out++ = 0xf10006b5; // subs x21,x21,#1
      const auto offset = std::uint32_t(begin - out) & 0x7ffff;
      *out++ = 0x54000001 | (offset << 5); // b.ne begin
      *out++ = 0xa9417bf5; // ldp x21,lr,[sp,#16]
      *out++ = 0xa8c253f3; // ldp x19,x20,[sp],#32
      *out++ = 0xd65f03c0; // ret
    }
    REQUIRE(space.protect(pc, 4096, kProtRead | kProtExec) == 0);
    const auto run = [&](unsigned loops) { return thread.call(pc, {1, table, loops}); };
    const auto first = measure(imports == 16 ? "first16" : "first256", imports, [&] { return run(1); });
    REQUIRE(first == 1 + imports);
    REQUIRE(run(16) == 1 + 16 * imports);
    constexpr unsigned calls = 1u << 20;
    const auto sum = measure(imports == 16 ? "imports16" : "imports256", calls, [&] { return run(calls / imports); });
    CHECK(sum == calls + 1);
    CHECK(thread.host_call.load() == 0);

    // Each short-lived worker attaches on a new host thread, enters the same
    // guest code once and exits. Include full startup, teardown and join.
    {
      constexpr unsigned workers = 16;
      const auto total = measure(imports == 16 ? "worker16" : "worker256", workers, [&] {
        std::uint64_t result = 0;
        for (unsigned i = 0; i < workers; ++i) {
          std::exception_ptr error;
          std::thread worker([&] {
            try {
              GuestThread guest(61400 + i);
              guest.attach_to_current_host_thread();
              result += guest.call(pc, {i, table, 1});
              finish_guest_thread(guest);
              guest.detach_from_current_host_thread();
            } catch (...) { error = std::current_exception(); }
          });
          worker.join();
          if (error) std::rethrow_exception(error);
        }
        return result;
      });
      CHECK(total == workers * imports + workers * (workers - 1) / 2);
    }
    space.free(pc);
    space.free(table);
  }
}

TEST_CASE("Translation invalidation visits each live guest CPU, including sparse slots") {
  const bool arm = process_config().isa() == GuestIsa::a32;
  auto& space = AddressSpace::get();
  space.initialize(process_config().isa());
  auto& backend = cpu_backend();
  if (backend.info().name == "native-a64") return;
  const auto pc = space.allocate(4096, kProtRead | kProtWrite | kProtExec, "[worker-scan]");
  REQUIRE(pc);
  auto* words = g2h<std::uint32_t>(pc);
  words[0] = arm ? 0xe3a00001 : 0xd2800020; // MOV R0,#1 / MOV X0,#1
  words[1] = arm ? 0xef000001 : 0xd4000021; // SVC #1
  std::array<std::unique_ptr<Cpu>, 8> cpus;
  auto observe = [&](unsigned value) {
    for (auto& cpu : cpus) if (cpu) {
      cpu->set_pc(pc);
      REQUIRE(cpu->run() == CpuExit::Svc);
      CHECK(cpu->x(0) == value);
    }
  };
  // Keep the code loaded in the last slot across removals and reuse.
  auto rewrite = [&](const char* label, unsigned value) {
    words[0] = arm ? 0xe3a00000u | value : 0xd2800000u | (value << 5);
    constexpr unsigned n = 4096;
    measure(label, n, [&] {
      for (unsigned i = 0; i < n; ++i) backend.invalidate(pc, 4);
      return n;
    });
    observe(value);
  };
  cpus[0] = backend.create_cpu();
  observe(1);
  rewrite("invalidate_one", 2);
  for (unsigned i = 1; i < cpus.size(); ++i) cpus[i] = backend.create_cpu();
  observe(2);
  rewrite("invalidate_eight", 3);
  for (unsigned i = 0; i < cpus.size() - 1; ++i) cpus[i].reset();
  rewrite("invalidate_sparse", 4);
  cpus[0] = backend.create_cpu();
  observe(4);
  rewrite("invalidate_refill", 5);
  cpus.back().reset();
  rewrite("invalidate_trim", 6);
  space.free(pc);
}

TEST_CASE("A64 pooled CPUs apply edits before the next guest entry") {
  if (process_config().isa() != GuestIsa::a64) return;
  if (const auto* pool = environment::getenv("VENTURE_JIT_CPU_POOL"); pool && !std::strtoul(pool, nullptr, 10)) return;
  auto& space = AddressSpace::get();
  space.initialize(GuestIsa::a64);
  auto& backend = cpu_backend();
  if (backend.info().name == "native-a64") return;
  const auto pc = space.allocate(4096, kProtRead | kProtWrite | kProtExec, "[worker-edit]");
  REQUIRE(pc);
  auto* words = g2h<std::uint32_t>(pc);
  words[0] = 0x91000400; // ADD X0, X0, #1
  words[1] = 0xd4000021; // SVC #1
  const auto use = [&] {
    auto cpu = backend.create_cpu();
    cpu->set_pc(pc);
    if (cpu->run() != CpuExit::Svc) throw std::runtime_error("worker did not reach SVC");
    const auto value = cpu->x(0);
    backend.retire_cpu(std::move(cpu));
    return value;
  };
  REQUIRE(use() == 1);
  constexpr unsigned count = 16384;
  const auto sum = measure("reuse", count, [&] {
    std::uint64_t result = 0;
    for (unsigned i = 0; i < count; ++i) result += use();
    return result;
  });
  CHECK(sum == count);
  // Model rewriting executable code while an existing worker is idle.
  // Account for queuing changes and the first execution after adoption.
  constexpr unsigned batches = 128;
  const auto edited = measure("reuse_edits", batches, [&] {
    std::uint64_t result = 0;
    for (unsigned i = 0; i < batches; ++i) {
      words[0] = 0x91000000u | ((i + 2) << 10);
      for (unsigned j = 0; j < 512; ++j) backend.invalidate(pc + j * 4, 4);
      result += use();
    }
    return result;
  });
  CHECK(edited == batches * (batches + 3) / 2);
  space.free(pc);
}

TEST_CASE("Workers bind the current thread without inheriting an HLE exception") {
  AddressSpace::get().initialize(process_config().isa());
  if (cpu_backend().info().name == "native-a64") return;
  const auto thunk = hle::thunk_address(add_import("toupper", [](hle::CallContext& ctx) {
    if (!ctx.x(0)) throw std::runtime_error("retiring");
    if (GuestThread::current() != &ctx.thread()) throw std::logic_error("stale worker");
    ctx.return_x(ctx.thread().tid());
  }));
  {
    GuestThread first(61441);
    first.attach_to_current_host_thread();
    first.cpu().set_x(0, 0);
    first.cpu().set_pc(thunk);
    // Exit the guest before rethrowing the callback exception.
    const auto reason = first.cpu().run();
    if (environment::getenv("VENTURE_TRACE_GL") || environment::getenv("VENTURE_TRACE_XR") ||
        environment::getenv("VENTURE_TRACE_AUDIO"))
      CHECK(reason == CpuExit::Svc);
    else
      REQUIRE(reason == CpuExit::HleException);
    first.detach_from_current_host_thread();
  }
  GuestThread second(61442);
  second.attach_to_current_host_thread();
  CHECK_NOTHROW(second.cpu().rethrow_hle_exception());
  CHECK(second.call(thunk, {1}) == 61442);
  second.detach_from_current_host_thread();
}

TEST_CASE("HLE dispatch preserves interrupted and declined calls, nesting and exceptions") {
  AddressSpace::get().initialize(process_config().isa());
  GuestThread thread(61361);
  thread.attach_to_current_host_thread();
  const auto id = add_import("toupper", [](hle::CallContext& ctx) {
    if (ctx.thread().host_call.load() != ctx.info().id + 1) throw std::logic_error("inactive import");
    if (shutdown_trace::enabled) {
      const auto snapshot = shutdown_trace::read(ctx.thread());
      if (!snapshot.entered || snapshot.last_hle != ctx.info().id) throw std::logic_error("missing snapshot");
    }
    if (startup_diagnostics::enabled) {
      auto& state = ctx.thread().startup_state;
      std::lock_guard lock(state.mutex);
      if (state.sample.hle != ctx.info().id) throw std::logic_error("missing startup sample");
    }
    throw std::runtime_error("handler");
  });
  const auto& info = hle::function(id);
  const auto conditional = add_import("tolower", increment, [](hle::CallContext& ctx) {
    if (!ctx.x(0)) return false;
    increment(ctx);
    return true;
  });
  const auto& guarded = hle::function(conditional);
  std::array<std::uint32_t, 16> values{};
  const hle::Registers regs(values.data());
  const auto before = thread.cpu_exits;
  thread.host_call.store(conditional + 1);
  thread.interrupted.store(true);
  CHECK_FALSE(hle::dispatch_registered_in_jit(thread, info, regs));
  thread.interrupted.store(false);
  CHECK_FALSE(hle::dispatch_registered_in_jit(thread, guarded, regs));
  CHECK(values[0] == 0);
  try {
    hle::dispatch_registered_in_jit(thread, info, regs);
    FAIL("exception lost");
  } catch (const std::runtime_error& error) {
    CHECK(hle::escaped_import(error) == "libc.so!toupper");
  }
  CHECK(thread.cpu_exits == before);
  if (shutdown_trace::enabled) CHECK_FALSE(shutdown_trace::read(thread).entered);
  CHECK(thread.host_call.load() == conditional + 1);
  if (startup_diagnostics::enabled) {
    std::lock_guard lock(thread.startup_state.mutex);
    CHECK(thread.startup_state.sample.hle == 0);
  }
  values[0] = 41;
  if (environment::getenv("VENTURE_TRACE_GL") || environment::getenv("VENTURE_TRACE_XR") ||
      environment::getenv("VENTURE_TRACE_AUDIO")) {
    // A traced import must run exactly once through the ordinary boundary.
    CHECK_FALSE(hle::dispatch_registered_in_jit(thread, guarded, regs));
    CHECK(values[0] == 41);
    CHECK(thread.cpu_exits == before);
    thread.cpu().set_x(0, 41);
    hle::dispatch(thread, conditional);
    CHECK(thread.cpu().x(0) == 42);
  } else {
    REQUIRE(hle::dispatch_registered_in_jit(thread, guarded, regs));
    CHECK(values[0] == 42);
    CHECK(thread.cpu_exits == before + 1);
  }
  CHECK(thread.host_call.exchange(0) == conditional + 1);
}
