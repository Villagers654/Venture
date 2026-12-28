// SPDX-License-Identifier: GPL-3.0-or-later
// Use actual symbol descriptors with small, deterministic host bodies. This
// measures marshalling and dispatch without requiring a graphics context.
#include <doctest/doctest.h>

#include "common/environment.h"
#include "core/a32_abi.h"
#include "core/address_space.h"
#include "core/error.h"
#include "core/hle_runtime.h"
#include "core/thread_runtime.h"
#include "fake_cpu32.h"

#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>

using namespace venture;
using namespace venture::hle;

namespace {
using Words = std::array<std::uint32_t, 16>;
std::uint32_t observed = 0;
int increment(int value) { return value + 1; }
int thread_id(CallContext& c) { return c.thread().tid(); }
GuestAddr key_value(CallContext&, int key) { return key == -1 ? 0x100000000ull : 0xfedcba98u; }
float first(float x, float) { return x; }
void mask(std::uint8_t red, std::uint8_t green, std::uint8_t blue, std::uint8_t alpha) {
  observed = red | (unsigned(green) << 8) | (unsigned(blue) << 16) | (unsigned(alpha) << 24);
}
void draw(std::uint32_t mode, int count, std::uint32_t type, const void* ptr) {
  observed = mode ^ std::uint32_t(count) ^ type ^ std::uint32_t(std::uintptr_t(ptr));
}
void uniform(int index, float x, float y, float z) {
  observed = std::uint32_t(index) ^ std::bit_cast<std::uint32_t>(x) ^
      std::bit_cast<std::uint32_t>(y) ^ std::bit_cast<std::uint32_t>(z);
}
void uniform4(int index, float x, float y, float z, float w) {
  uniform(index, x, y, z);
  observed ^= std::bit_cast<std::uint32_t>(w);
}
void image(unsigned target, int level, int format, int width, int height, int border,
           unsigned type, unsigned data, const void* pointer) {
  observed = target + 2u * level + 3u * format + 4u * width + 5u * height + 6u * border +
      7u * type + 8u * data + 9u * std::uint32_t(std::uintptr_t(pointer));
}
int compare(const void* a, const void* b, std::size_t count) {
  observed = std::uint32_t(std::uintptr_t(a) ^ std::uintptr_t(b) ^ count);
  return 0;
}
int fail_word(int) { throw a32::AbiError{err::kEINVAL}; }
void nope(CallContext&) { throw std::logic_error("unexpected A64 handler"); }

template<auto Fn>
const FunctionInfo& install(const char* library, const char* symbol) {
  return function(register_function(library, symbol, a32::wrap32<Fn>(), nullptr, Execution::InJit));
}
const FunctionInfo& dynamic_draw() {
  const auto handler = a32::bind_dynamic<decltype(draw)>(nope, [](CallContext& c) {
    a32::invoke(reinterpret_cast<decltype(&draw)>(c.user()), c);
  });
  return function(register_function("libGLESv2.so", "glDrawElements", handler,
                                    reinterpret_cast<void*>(&draw), Execution::InJit));
}

template<class F>
void measure(const char* name, const char* path, bool direct, unsigned calls, F&& body) {
  const auto start = std::chrono::steady_clock::now();
  const auto result = body();
  const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
  REQUIRE(result);
  std::printf("a32-words case=%s path=%s direct=%d calls=%u ns=%.3f\n", name, path, int(direct), calls, ns / calls);
}
} // namespace

TEST_CASE("A32 register dispatch matches the descriptor cursor on both register sources") {
  GuestThread thread(61470);
  test::FakeCpu32 cpu;
  const auto& add = install<increment>("libc.so", "abs");
  const auto& key = install<key_value>("libc.so", "pthread_getspecific");
  const auto& fp = install<first>("libm.so", "atan2f");
  const auto& gl = dynamic_draw();
  const auto& rgba = install<mask>("libGLESv2.so", "glColorMask");
  CHECK(rgba.a32_plain_words);
  const auto& u = install<uniform>("libGLESv2.so", "glUniform3f");
  const auto& bad = install<fail_word>("libc.so", "toupper");
  const bool trace = environment::getenv("VENTURE_TRACE_A32_HLE") != nullptr;
  CHECK(add.a32_plain_words == !trace);
  CHECK(key.a32_plain_words);
  CHECK(gl.a32_plain_words);
  CHECK(fp.a32_plain_words);
  CHECK(u.a32_plain_words);
  CHECK(bad.a32_plain_words);
  for (const bool direct : {false, true}) {
    for (const bool borrowed : {false, true}) {
      CAPTURE(direct);
      CAPTURE(borrowed);
      auto run = [&](FunctionInfo info, Words values) {
        if (!direct) info.a32_plain_words = false;
        for (int i = 0; i < 4; ++i) cpu.set_x(i, borrowed ? 0xdeadbeef : values[i]);
        const auto before = values;
        CallContext ctx(thread, cpu, info, borrowed ? Registers(values.data()) : Registers{});
        thread.set_errno(0);
        info.handler(ctx);
        if (borrowed) CHECK(cpu.x(0) == 0xdeadbeefu);
        for (int i = 2; i < 4; ++i) CHECK(ctx.x(i) == before[i]);
        return std::array{ctx.x(0), ctx.x(1)};
      };
      CHECK(run(add, {0xfffffffe, 9})[0] == UINT32_MAX);
      CHECK(run(key, {42, 9})[0] == 0xfedcba98u);
      const auto overflow = run(key, {UINT32_MAX, 9});
      CHECK(overflow[0] == UINT32_MAX);
      CHECK(overflow[1] == UINT32_MAX);
      CHECK(*thread.errno_location() == err::kEOVERFLOW);
      CHECK(run(bad, {12})[0] == UINT32_MAX);
      CHECK(*thread.errno_location() == err::kEINVAL);
      for (auto bits : {0x80000000u, 0x7fc12345u, 0x7f800000u, 0x3f880001u}) {
        const auto result = run(fp, {bits, 0xff880021});
        CHECK(result[0] == bits);
        CHECK(result[1] == 0xff880021u);
      }
      run(rgba, {0x12340000, 0x2ff, 0x80000080, 0xffffff01});
      CHECK(observed == 0x0180ff00u);
      CHECK(run(gl, {3, 0xfffffff0, 7, 0x9abc0100})[0] == 3);
      CHECK(observed == (3u ^ 0xfffffff0u ^ 7u ^ 0x9abc0100u));
      run(u, {4, 0x80000000, 0x7fc0abcd, 0x3f800000});
      CHECK(observed == (4u ^ 0x80000000u ^ 0x7fc0abcdu ^ 0x3f800000u));
    }
  }
}

TEST_CASE("A32 stack words stop at the final argument and reject a partially readable call before entering host code") {
  GuestThread thread(61472);
  test::FakeCpu32 cpu;
  test::LowMemory32 memory(true);
  auto& space = AddressSpace::get();
  const auto guard = memory.address + 32768;
  REQUIRE(space.protect(guard, 32768, kProtNone) == 0);
  auto entry = install<image>("libGLESv2.so", "glTexImage2D");
  REQUIRE(entry.a32_plain_words);
  const std::uint32_t tail[]{5, 6, 7, 8, 0xf0000009};
  std::memcpy(g2h(guard - sizeof(tail)), tail, sizeof(tail));
  for (bool direct : {false, true}) for (bool borrow : {false, true}) {
    entry.a32_plain_words = direct;
    for (auto address : {guard - sizeof(tail), guard - 16, GuestAddr(0xfffffff8)}) {
      CAPTURE(direct);
      CAPTURE(borrow);
      CAPTURE(address);
      Words args{1, 2, 3, 4};
      args[13] = std::uint32_t(address);
      for (int i = 0; i < 4; ++i) cpu.set_x(i, args[i]);
      cpu.set_sp(borrow ? 0 : address);
      CallContext ctx(thread, cpu, entry, borrow ? Registers(args.data()) : Registers{});
      observed = 0;
      thread.set_errno(0);
      entry.handler(ctx);
      if (address == guard - sizeof(tail)) {
        CHECK(observed == (204u + 9u * 0xf0000009u));
        CHECK(ctx.x(0) == 1);
        CHECK(*thread.errno_location() == 0);
      } else {
        CHECK(observed == 0);
        CHECK(ctx.x(0) == UINT32_MAX);
        CHECK(ctx.x(1) == UINT32_MAX);
        CHECK(*thread.errno_location() == err::kEFAULT);
      }
    }
  }
}

TEST_CASE("A32 exact-width integers ignore register padding") {
  using namespace hle::a32;
  const auto check = +[](std::int8_t i, std::uint8_t u, std::int16_t s, std::uint16_t t) {
    CHECK(i == -91);
    CHECK(u == 0xfe);
    CHECK(s == -32767);
    CHECK(t == 0xfedc);
  };
  constexpr Type args[]{{Kind::I8}, {Kind::U8}, {Kind::I16}, {Kind::U16}};
  Descriptor d{"test", "small", {Kind::Void}, args, false, "test"};
  REQUIRE(check_signature(check, d).plain_words);
  test::FakeCpu32 cpu;
  FunctionInfo info{nullptr, nullptr, "test", "small"};
  info.a32 = &d;
  for (bool plain : {false, true}) {
    info.a32_plain_words = plain;
    Words words{0x800080a5, 0xc00001fe, 0x55558001, 0xabcdfedc};
    const auto before = words;
    CallContext ctx(cpu, info, Registers(words.data()));
    a32::invoke(check, ctx);
    CHECK(words == before);
  }
}

TEST_CASE("A32 registration leaves widened arguments, narrow results, paired and Out calls on the cursor") {
  using namespace hle::a32;
  const auto check = []<class R, class... A>(R (*fn)(A...), Kind result, std::initializer_list<Type> args) {
    Descriptor d{"test", "test", {result}, {args.begin(), args.size()}, false, "test"};
    const auto c = check_signature(fn, d);
    CHECK(c.compatible);
    CHECK_FALSE(c.plain_words);
  };
  check(+[](int, int, int, int, int, int, int, int, int, int, int, int, int) {}, Kind::Void,
        {{Kind::I32}, {Kind::I32}, {Kind::I32}, {Kind::I32}, {Kind::I32}, {Kind::I32}, {Kind::I32},
         {Kind::I32}, {Kind::I32}, {Kind::I32}, {Kind::I32}, {Kind::I32}, {Kind::I32}});
  check(+[](int) {}, Kind::Void, {{Kind::I8}});
  check(+[](bool) {}, Kind::Void, {{Kind::U8}});
  check(+[](std::uint16_t) {}, Kind::Void, {{Kind::U8}});
  check(+[](std::uint8_t, int) {}, Kind::Void, {{Kind::U8}, {Kind::I16}});
  check(+[](int) -> int { return 3; }, Kind::U16, {{Kind::I32}});
  check(+[](double) {}, Kind::Void, {{Kind::F64}});
  check(+[](std::int64_t) {}, Kind::Void, {{Kind::I32}});
  check(+[](std::uint64_t*) {}, Kind::Void, {{Kind::OutSize}});
  FunctionInfo adapter{wrap<increment>(), nullptr, "libc.so", "labs"};
  register_adapter("libc.so", "labs", nope);
  adapter.a32_plain_words = true;
  prepare(adapter);
  CHECK(adapter.handler == nope);
  CHECK_FALSE(adapter.a32_plain_words);
}

TEST_CASE("A32 register arguments in imported functions and a real guest loop") {
  GuestThread thread(61471);
  thread.attach_to_current_host_thread();
  const auto& add = install<increment>("libc.so", "abs");
  // Same A32 invocation with the registration shortcut disabled. Both
  // variants run through published thunks of the same guest signature.
  const auto slow = a32::bind_handler(
      [](CallContext&) { throw std::logic_error("unexpected A64 control"); },
      [](CallContext& c) { a32::invoke(increment, c); },
      [](const a32::Descriptor& d) {
        auto check = a32::check_signature(increment, d);
        check.plain_words = false;
        return check;
      });
  const auto& control = function(register_function("libc.so", "abs", slow, nullptr, Execution::InJit));
  REQUIRE(add.a32_plain_words);
  REQUIRE_FALSE(control.a32_plain_words);
  const auto& tid = install<thread_id>("libc.so", "gettid");
  const auto& gl = dynamic_draw();
  const auto& u = install<uniform>("libGLESv2.so", "glUniform3f");
  const auto& u4 = install<uniform4>("libGLESv2.so", "glUniform4f");
  const auto& tex = install<image>("libGLESv2.so", "glTexImage2D");
  const auto& cmp = install<compare>("libc.so", "memcmp");
  const auto& key = install<key_value>("libc.so", "pthread_getspecific");
  const auto& fp = install<first>("libm.so", "atan2f");
  const bool reverse = environment::getenv("VENTURE_TEST_REVERSE") != nullptr;
  const auto bench = [&](FunctionInfo info, Words initial, std::uint32_t expected, std::uint32_t effect) {
    REQUIRE(info.a32_plain_words);
    constexpr unsigned n = 250000;
    for (const bool direct : {reverse, !reverse}) {
      info.a32_plain_words = direct;
      auto regs = initial;
      auto run = [&](unsigned count) {
        observed = 0;
        for (unsigned i = 0; i < count; ++i)
          if (!dispatch_registered_in_jit(thread, info, Registers(regs.data()))) return false;
        return regs[0] == expected && observed == effect;
      };
      REQUIRE(run(128));
      regs = initial;
      measure(info.name.c_str(), "dispatch", direct, n, [&] { return run(n); });
    }
  };
  bench(tid, {}, 61471, 0);
  bench(gl, {7, 0xfffffff0, 9, 0x99887760}, 7, 7u ^ 0xfffffff0u ^ 9u ^ 0x99887760u);
  bench(u, {2, 0x80000000, 0x43801234, 0x7fc04041}, 2, 2u ^ 0x80000000u ^ 0x43801234u ^ 0x7fc04041u);
  test::LowMemory32 memory;
  const std::uint32_t tail[]{5, 6, 7, 8, 9};
  std::memcpy(memory.at<void>(), tail, sizeof(tail));
  Words args{1, 2, 3, 4};
  args[13] = std::uint32_t(memory.address);
  bench(u4, args, 1, 1u ^ 2u ^ 3u ^ 4u ^ 5u);
  bench(tex, args, 1, 285);
  bench(cmp, {0, 0x80123456, 0xfedcba98}, 0, 0x80123456u ^ 0xfedcba98u);
  bench(key, {14}, 0xfedcba98, 0);
  bench(fp, {0xc0134567, 0x3f800000}, 0xc0134567, 0);
  // The ARM loop saves LR and invokes the real import thunk via BLX R4.
  constexpr std::uint32_t code[]{0xe92d4070, 0xe1a04001, 0xe1a05002, 0xe12fff34,
                                 0xe2555001, 0x1afffffc, 0xe8bd8070};
  auto& space = AddressSpace::get();
  const auto pc = space.allocate(4096, kProtRead | kProtWrite, "[register arguments]");
  REQUIRE(pc);
  std::memcpy(g2h(pc), code, sizeof(code));
  REQUIRE(space.protect(pc, 4096, kProtRead | kProtExec) == 0);
  constexpr unsigned calls = 500000;
  for (const bool direct : {reverse, !reverse}) {
    auto thunk = direct ? add.thunk : control.thunk;
    REQUIRE(thread.call(pc, {1, thunk, 256}) == 257);
    measure("abs", "guest", direct, calls, [&] {
      return thread.call(pc, {1, thunk, calls}) == calls + 1;
    });
  }
  CHECK(thread.host_call.load() == 0);
  space.free(pc);
}
