// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic A64 indirect exits and calls through a register. Check the
// architectural state on cold misses and warmed hits, including replay.
#include <dynarmic/backend/x64/host_feature.h>
#include <dynarmic/interface/A64/a64.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>
#include <xmmintrin.h>

namespace {
using namespace Dynarmic;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
constexpr u64 base = 0x10000;
constexpr unsigned first = 16, stride = 16;
constexpr u64 pc(unsigned word) { return base + 4 * word; }
constexpr u32 svc = 0xd4000021;
constexpr u32 ret = 0xd65f03c0;

void require(bool ok, const char* what) {
  if (!ok) throw std::runtime_error(what);
}

struct Program : A64::UserCallbacks {
  std::array<u32, 256> words{};
  A64::Jit* jit = nullptr;
  std::optional<u32> MemoryReadCode(u64 p) override {
    if (p < base || p >= pc(words.size()) || p % 4) return {};
    return words[(p - base) / 4];
  }
  void CallSVC(u32) override { jit->HaltExecution(HaltReason::UserDefined1); }
  u64 MemoryRead(u64, std::size_t) override { throw std::runtime_error("read"); }
  A64::Vector MemoryRead128(u64) override { throw std::runtime_error("read128"); }
  void MemoryWrite(u64, u64, std::size_t) override { throw std::runtime_error("write"); }
  void MemoryWrite128(u64, A64::Vector) override { throw std::runtime_error("write128"); }
  void ExceptionRaised(u64, A64::Exception) override { throw std::runtime_error("exception"); }
  void AddTicks(u64) override {}
  u64 GetTicksRemaining() override { return 100000000; }
  u64 MemoryAtomic(u64, std::size_t, A64::AtomicOp, u64, u64) override { throw std::runtime_error("atomic"); }
  A64::Vector MemoryAtomicCompareAndSwap128(u64, A64::Vector, A64::Vector) override { throw std::runtime_error("atomic128"); }
  u64 GetCNTPCT() override { return 0; }
};

enum class Route { Branch, Call, Direct };
enum class Dispatch { Site, Two, Table, Shared, Dispatcher };
struct Shape {
  const char* name;
  Route route;
  Dispatch dispatch;
  unsigned reg;
  bool local_pop = false;
  unsigned targets = 1;
  bool skewed = false;
  bool diverse = false;
};
constexpr Shape shapes[] = {
    {"br_pinned", Route::Branch, Dispatch::Site, 8},
    {"br_scratch", Route::Branch, Dispatch::Site, 16},
    {"br_rotate", Route::Branch, Dispatch::Site, 8, false, 2},
    {"br_eight", Route::Branch, Dispatch::Site, 8, false, 8},
    {"br_skew", Route::Branch, Dispatch::Site, 8, false, 4, true},
    {"br_two", Route::Branch, Dispatch::Two, 8, false, 2},
    {"br_two_rotate", Route::Branch, Dispatch::Two, 8, false, 4},
    {"br_table", Route::Branch, Dispatch::Table, 8},
    {"br_shared", Route::Branch, Dispatch::Shared, 8},
    {"br_dispatcher", Route::Branch, Dispatch::Dispatcher, 8},
    {"blr_shared_pop", Route::Call, Dispatch::Site, 8},
    {"blr_local_pop", Route::Call, Dispatch::Site, 8, true},
    {"blr_rotate", Route::Call, Dispatch::Site, 8, true, 2},
    {"blr_eight", Route::Call, Dispatch::Site, 8, true, 8},
    {"blr_skew", Route::Call, Dispatch::Site, 8, true, 4, true},
    {"blr_shared_rotate", Route::Call, Dispatch::Site, 8, false, 4},
    {"blr_table", Route::Call, Dispatch::Table, 16, true},
    {"bl_local_pop", Route::Direct, Dispatch::Site, 8, true},
    {"bl_shared_pop", Route::Direct, Dispatch::Site, 8},
    {"blr_diverse", Route::Call, Dispatch::Site, 8, true, 8, false, true},
    {"blr_diverse_shared", Route::Call, Dispatch::Site, 8, false, 8, false, true},
};

A64::UserConfig configure(Program& program, Shape shape) {
  A64::UserConfig c;
  c.callbacks = &program;
  c.fastmem_pointer = 0;
  c.fastmem_address_space_bits = 64;
  c.silently_mirror_fastmem = false;
  c.enable_register_cache = true;
  c.enable_cycle_counting = false;
  c.enable_bounded_halt_polling = true;
  c.cold_code_region = true;
  c.compact_block_links = true;
  c.adjacent_block_links = true;
  c.nzcv_exit_liveness = true;
  c.block_alignment = 1;
  c.fast_dispatch_table_bits = 16;
  c.fast_dispatch_table_pages = true;
  c.dispatch_site_cache = shape.dispatch == Dispatch::Site || shape.dispatch == Dispatch::Two;
  c.dispatch_site_second_target = shape.dispatch == Dispatch::Two;
  c.inline_fast_dispatch = shape.dispatch == Dispatch::Table;
  if (shape.dispatch == Dispatch::Dispatcher) c.optimizations &= ~OptimizationFlag::FastDispatch;
  c.inline_rsb_pop = shape.local_pop;
  c.code_cache_size = 32 << 20;
  return c;
}

// A miss can translate a new block while Run is active. The code reader is
// allowed to stop execution or request eviction before its first instruction.
void stop_during_lookup(Dispatch dispatch, bool cached) {
  enum class Request { Halt, Range, Clear };
  struct Reader final : Program {
    bool armed = false;
    Request request = Request::Halt;
    std::optional<u32> MemoryReadCode(u64 address) override {
      if (armed && address == pc(first)) {
        armed = false;
        if (request == Request::Clear)
          jit->ClearCache();
        else if (request == Request::Range)
          jit->InvalidateCacheRange(address, 4);
        else
          jit->HaltExecution(HaltReason::UserDefined2);
      }
      return Program::MemoryReadCode(address);
    }
  } program;
  program.words[0] = 0x91000529;  // ADD X9, X9, #1 (caller-saved host register)
  program.words[1] = 0x91000694;  // ADD X20, X20, #1 (callee-saved host register)
  program.words[2] = 0xd61f0100;  // BR X8
  program.words[first + 1] = svc;
  auto config = configure(program, {"lookup", Route::Branch, dispatch, 8});
  config.enable_register_cache = cached;
  A64::Jit jit(config);
  program.jit = &jit;
  for (auto request : {Request::Halt, Request::Range, Request::Clear}) {
    const bool clear = request != Request::Halt;
    jit.ClearCache();
    program.words[first] = 0x91000484;  // ADD X4, X4, #1
    program.request = request;
    program.armed = true;
    jit.SetPC(base);
    jit.SetRegister(8, pc(first));
    jit.SetRegister(4, 19);
    jit.SetRegister(9, 40);
    jit.SetRegister(20, 50);
    constexpr u32 fpcr = 0x01400000;  // FZ and nondefault rounding
    jit.SetFpcr(fpcr);
    const auto host_control = _mm_getcsr() & 0xffc0;
    const auto reason = jit.Run();
    require((_mm_getcsr() & 0xffc0) == host_control && jit.GetFpcr() == fpcr, "lookup FP control");
    require(jit.GetRegister(9) == 41 && jit.GetRegister(20) == 51, "lookup register flush");
    require(!program.armed, "cold lookup reached reader");
    require(reason == (clear ? HaltReason::CacheInvalidation : HaltReason::UserDefined2), "lookup halt");
    require(jit.GetPC() == pc(first) && jit.GetRegister(4) == 19, "stopped before target");

    // After eviction only the replacement may execute. Check both the
    // direct resume and a fresh visit through the dispatch site.
    if (clear) program.words[first] = 0x91000884;  // ADD X4, X4, #2
    const u64 increment = clear ? 2 : 1;
    for (u64 visit = 1; visit <= 3; ++visit) {
      if (visit != 1) jit.SetPC(base);
      require(jit.Run() == HaltReason::UserDefined1, "lookup resume exit");
      require(jit.GetPC() == pc(first + 2) && jit.GetRegister(4) == 19 + visit * increment, "lookup resume state");
      require(jit.GetRegister(9) == 40 + visit && jit.GetRegister(20) == 50 + visit, "lookup resumed registers");
    }
  }
}

void loop(Program& p, Shape s) {
  p.words[0] = s.route == Route::Direct ? 0x94000000u | first :
               (s.route == Route::Branch ? 0xd61f0000u : 0xd63f0000u) | (s.reg << 5);
  p.words[1] = 0xf1000463; // SUBS X3, X3, #1
  p.words[2] = 0x54ffffc1; // B.NE to word 0
  p.words[3] = svc;
  for (unsigned i = 0; i < s.targets; ++i) {
    unsigned at = first + i * stride;
    p.words[at++] = 0x91000084 | ((i + 1) << 10); // ADD X4, X4, #target
    if (s.skewed) {
      p.words[at++] = 0x910004e7; // ADD X7, X7, #1
      p.words[at++] = 0x92400ce7; // AND X7, X7, #15
      p.words[at++] = 0xf86778c8; // LDR X8, [X6, X7, LSL #3]
    } else if (s.targets > 1) {
      // Alternate the target by advancing X8 one function or wrapping to the first.
      p.words[at++] = i + 1 == s.targets ? 0xd1000108 | (i * stride * 4 << 10)
                                         : 0x91000108 | (stride * 4 << 10);
    }
    // Vary the work and generated size of each callee independently of
    // the alignment sweep. Every added counter remains observable on exit.
    if (s.diverse) {
      for (unsigned j = 0; j < i; ++j) {
        const auto reg = 11 + j;
        p.words[at++] = 0x91000400 | (reg << 5) | reg; // ADD Xn, Xn, #1
      }
    }
    p.words[at] = s.route == Route::Branch ? 0x14000000u | ((1 - at) & 0x03ffffff) : ret;
  }
}

double run(A64::Jit& jit, Shape s, unsigned count, u64 tag = 0, u32 fpcr = 0, bool changed = false) {
  // An indirect target table with 75% of calls going to the first function.
  constexpr std::array<unsigned, 16> skew{0, 0, 0, 1, 0, 0, 2, 0, 0, 0, 0, 0, 3, 0, 1, 0};
  alignas(64) std::array<u64, skew.size()> targets{};
  const unsigned period = s.skewed ? skew.size() : s.targets;
  u64 sum = 0;
  for (unsigned i = 0; i < period; ++i) {
    const unsigned id = s.skewed ? skew[i] : i;
    targets[i] = pc(first + id * stride) | tag;
    sum += (count / period + (i < count % period)) * (changed && id == 0 ? 3 : id + 1);
  }
  jit.ClearHalt(HaltReason::UserDefined1);
  jit.SetPC(base);
  jit.SetFpcr(fpcr);
  jit.SetRegister(s.reg, targets[0]);
  jit.SetRegister(6, reinterpret_cast<std::uintptr_t>(targets.data()));
  jit.SetRegister(7, 0);
  jit.SetRegister(3, count);
  jit.SetRegister(4, 0);
  jit.SetRegister(30, 0x55);
  if (s.diverse)
    for (unsigned i = 0; i < period; ++i) jit.SetRegister(11 + i, 0);
  const auto start = std::chrono::steady_clock::now();
  const auto reason = jit.Run();
  const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
  require(Has(reason, HaltReason::UserDefined1) && jit.GetPC() == pc(4), "exit PC");
  require(jit.GetRegister(3) == 0 && jit.GetRegister(4) == sum, "loop sum");
  require(jit.GetRegister(s.reg) == targets[count % period], "branch register");
  require(jit.GetRegister(7) == (s.skewed ? count % period : 0), "table index");
  require(jit.GetRegister(30) == (s.route == Route::Branch ? 0x55 : pc(1)), "LR");
  require(jit.GetPstate() == 0x60000000 && jit.GetFpcr() == fpcr, "flags");
  if (s.diverse) {
    for (unsigned j = 0; j < period; ++j) {
      const auto extra = count % period;
      const auto expected = (count / period) * (period - j - 1) + (extra > j ? extra - j - 1 : 0);
      require(jit.GetRegister(11 + j) == expected, "callee register state");
    }
  }
  return ns / count;
}

// Precompile caller, continuation and callees in different orders. Leave
// independent gaps between them to vary relative branch addresses as well
// as overall code alignment, while keeping the actual guest work fixed.
void scattered(Shape s, u32 fpcr = 0) {
  const u64 mode = u64(fpcr) << 37;
  Program p;
  loop(p, s);
  A64::Jit jit(configure(p, s));
  p.jit = &jit;
  u32 seed = 31415;
  const auto pick = [&](unsigned limit) {
    seed = seed * 1664525u + 1013904223u;
    return unsigned((u64(seed) * limit) >> 32);
  };
  constexpr unsigned n = 32768;
  std::array<double, 192> timings{};
  for (auto& ns : timings) {
    jit.ClearCache();
    std::array<unsigned, 10> order{0, 1};
    unsigned remaining = 2 + s.targets;
    for (unsigned i = 0; i < s.targets; ++i) order[2 + i] = first + i * stride;
    unsigned at = 160;
    while (remaining) {
      for (unsigned gap = pick(5); gap; --gap) {
        p.words[at] = 0x91000484;
        p.words[at + 1] = svc;
        require(jit.Precompile(pc(at) | mode), "scattered prefix");
        at += 2;
      }
      const unsigned index = pick(remaining);
      require(jit.Precompile(pc(order[index]) | mode), "scattered target");
      order[index] = order[--remaining];
    }
    run(jit, s, 512, 0, fpcr);
    ns = run(jit, s, n, 0, fpcr);
  }
  std::sort(timings.begin(), timings.end());
  std::printf("indirect case=%sscatter_%s iterations=%u layouts=%zu ns=%.3f\n", fpcr ? "ftz_" : "", s.name, n, timings.size(),
              (timings[95] + timings[96]) / 2);
}

void check(Shape s, u32 fpcr = 0) {
  Program p;
  loop(p, s);
  const auto c = configure(p, s);
  A64::Jit jit(c);
  p.jit = &jit;
  run(jit, s, 7);
  run(jit, s, 9, 0xa500000000000000ull);
  run(jit, s, 8, 0, 0x00400000);
  if (fpcr) {
    run(jit, s, 11, 0xab00000000000000ull, fpcr);
    run(jit, s, 7, u64(fpcr) << 37, 0); // raw tag resembles a nonzero mode
  }
  p.words[first] = 0x91000c84; // ADD X4, X4, #3
  jit.InvalidateCacheRange(pc(first), 4);
  run(jit, s, 2 * s.targets, 0, 0, true);
  if (fpcr) run(jit, s, 2 * s.targets, 0, fpcr, true);
  p.words[first] = 0x91000484;

  // Avoid comparing one lucky code alignment against one unlucky alignment.
  // Vary how much unrelated code precedes the loop, then time warmed execution.
  constexpr unsigned n = 125000;
  std::array<double, 32> timings{};
  for (unsigned i = 0; i < timings.size(); ++i) {
    jit.ClearCache();
    for (unsigned j = 0; j < i; ++j) {
      const unsigned at = 160 + j * 2;
      p.words[at] = 0x91000484; // ADD X4, X4, #1
      p.words[at + 1] = 0x14000000u | ((0 - at) & 0x03ffffff); // B to word 1
      require(jit.Precompile(pc(at) | (u64(fpcr) << 37)), "precompile prefix");
    }
    run(jit, s, 256, 0, fpcr);
    timings[i] = run(jit, s, n, 0, fpcr);
  }
  std::sort(timings.begin(), timings.end());
  const double ns = (timings[timings.size() / 2 - 1] + timings[timings.size() / 2]) / 2;
  std::printf("indirect case=%s%s iterations=%u layouts=%zu ns=%.3f\n", fpcr ? "ftz_" : "", s.name, n, timings.size(), ns);
}

// Two different functions share the same low 32 PC bits. Start with
// address zero so an uninitialized entry can never pass as a hit.
void high_targets(Dispatch dispatch, const char* name, bool disable = false, bool census = false) {
  constexpr u64 high = u64{1} << 32;
  struct Targets final : Program {
    unsigned low_add = 1, high_add = 2;
    std::optional<u32> MemoryReadCode(u64 addr) override {
      if (addr == 0 || addr == high)
        return 0x91000084 | ((addr ? high_add : low_add) << 10); // ADD X4,X4,#value
      if (addr == 4 || addr == high + 4) return 0xca0a0108; // EOR X8,X8,X10
      if (addr == 8 || addr == high + 8) return 0xd61f0120; // BR X9
      return Program::MemoryReadCode(addr);
    }
  } p;
  p.words = {0xd61f0100, 0xf1000463, 0x54ffffc1, svc}; // BR X8 / SUBS X3,X3,#1 / B.NE / SVC
  auto c = configure(p, {name, Route::Branch, dispatch, 8});
  std::array<u64, 6> counters{};
  if (census) c.fast_dispatch_census = counters.data();
  if (disable) c.disabled_host_features = ~u32(0);
  A64::Jit jit(c);
  p.jit = &jit;
  const auto run_pair = [&](unsigned count, u32 fpcr = 0) {
    jit.ClearHalt(HaltReason::UserDefined1);
    jit.SetPC(base);
    jit.SetFpcr(fpcr);
    jit.SetRegister(3, count);
    jit.SetRegister(4, 0);
    jit.SetRegister(8, 0);
    jit.SetRegister(9, pc(1));
    jit.SetRegister(10, high);
    const auto start = std::chrono::steady_clock::now();
    const auto reason = jit.Run();
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    require(Has(reason, HaltReason::UserDefined1) && jit.GetPC() == pc(4), "high target exit");
    const u64 expected = ((count + 1) / 2) * p.low_add + (count / 2) * p.high_add;
    require(jit.GetRegister(4) == expected && jit.GetRegister(8) == (count % 2) * high, "target alias");
    require(jit.GetRegister(3) == 0 && jit.GetFpcr() == fpcr, "high target state");
    return ns / count;
  };
  run_pair(25);
  run_pair(18, 1 << 22);
  // Exercise all combinations of the six FPCR bits in a block key.
  const auto mode = [](u32 i) { return ((i & 31) << 22) | ((i >> 5) << 19); };
  if (dispatch == Dispatch::Site)
    for (u32 i = 0; i < 64; ++i) run_pair(5, mode(i));
  p.high_add = 7;
  jit.InvalidateCacheRange(high, 4);
  run_pair(15, 1 << 22);
  if (dispatch == Dispatch::Site)
    for (u32 i = 64; i; --i) run_pair(6, mode(i - 1));
  run_pair(12);
  p.low_add = 4;
  jit.InvalidateCacheRange(0, 1);
  run_pair(17);
  run_pair(16, 1 << 22);
  jit.ClearCache();
  p.low_add = 3;
  p.high_add = 1;
  run_pair(256);
  if (census) {
    counters.fill(0);
    run_pair(1024);
    require(counters[2] == 2048, "high target dispatch count");
    using namespace Dynarmic::Backend::X64;
    if ((GetHostFeatures(c.disabled_host_features) & HostFeature::SSE42) != HostFeature{})
      require(counters[3] == 0, "warmed high targets still evict each other");
    std::printf("dispatch census lookups=%llu misses=%llu\n",
                static_cast<unsigned long long>(counters[2]), static_cast<unsigned long long>(counters[3]));
  } else if (!disable) {
    constexpr unsigned count = 65536;
    std::array<double, 25> timings{};
    for (unsigned i = 0; i < timings.size(); ++i) {
      jit.ClearCache();
      for (unsigned j = 0; j < i; ++j) {
        const unsigned at = 160 + j * 2;
        p.words[at] = 0x91000484;
        p.words[at + 1] = svc;
        require(jit.Precompile(pc(at)), "high target prefix");
      }
      run_pair(256);
      timings[i] = run_pair(count);
    }
    std::sort(timings.begin(), timings.end());
    std::printf("indirect case=%s iterations=%u layouts=%zu ns=%.3f\n", name, count, timings.size(), timings[12]);
  }
}

void link_alias() {
  // BLR X30 reads the old target before writing its link. The callee
  // returns through X9, leaving X30 as a separately checked result.
  for (bool cached : {false, true}) for (bool local : {false, true}) {
    Program p;
    p.words[0] = 0xd63f03c0; // BLR X30
    p.words[1] = svc;
    p.words[first] = 0xaa1e03e9;     // MOV X9, X30
    p.words[first + 1] = 0xd65f0120; // RET X9
    auto c = configure(p, {"alias", Route::Call, Dispatch::Site, 30, local});
    c.enable_register_cache = cached;
    A64::Jit jit(c);
    p.jit = &jit;
    for (const u32 fpcr : {0u, 0x07c80000u}) for (const u64 tag : {0ull, 0xaa00000000000000ull, 0ull}) {
      jit.SetFpcr(fpcr);
      jit.ClearHalt(HaltReason::UserDefined1);
      jit.SetPC(base);
      jit.SetRegister(30, pc(first) | tag);
      jit.SetRegister(9, 0);
      require(Has(jit.Run(), HaltReason::UserDefined1), "aliased branch");
      require(jit.GetPC() == pc(2) && jit.GetRegister(30) == pc(1) && jit.GetRegister(9) == pc(1), "aliased link");
    }
  }
}

void replay(Dispatch policy, u32 fpcr = 0, bool local_pop = true) {
  const u64 entry = base | (u64(fpcr) << 37);
  Program p;
  const Shape s{"replay", Route::Call, policy, 8, local_pop, 4};
  const u64 callee = pc(first) | (u64(fpcr) << 37);
  loop(p, s);
  auto c = configure(p, s);
  std::map<u64, std::vector<std::uint8_t>> blocks;
  c.portable_block_sink = [&](u64 descriptor, const std::uint8_t* data, std::size_t size) {
    blocks[descriptor].assign(data, data + size);
  };
  {
    A64::Jit jit(c);
    p.jit = &jit;
    run(jit, s, 17, 0, fpcr);
  }
  require(blocks.contains(entry), "capture dispatch site");
  require(blocks.contains(callee), "capture return");
  bool supplied = false, returned = false, recompiled = false;
  c.portable_block_source = [&](u64 descriptor) -> std::pair<const std::uint8_t*, std::size_t> {
    const auto it = blocks.find(descriptor);
    if (it == blocks.end()) return {};
    if (descriptor == entry) supplied = true;
    if (descriptor == callee) returned = true;
    return {it->second.data(), it->second.size()};
  };
  c.portable_block_sink = [&](u64 descriptor, const std::uint8_t*, std::size_t) {
    if (descriptor == entry || descriptor == callee) recompiled = true;
  };
  A64::Jit jit(c);
  p.jit = &jit;
  run(jit, s, 19, 0, fpcr);
  run(jit, s, 5, 0xab00000000000000ull, fpcr);
  require(supplied && returned && !recompiled, "install dispatch site and return");
}
} // namespace

int main() {
  try {
    for (auto s : shapes) {
      check(s);
      if (s.targets > 1) scattered(s);
      if (s.route != Route::Direct) check(s, 1u << 24); // FZ
      if (s.targets > 1) scattered(s, 1u << 24);
    }
    for (auto dispatch : {Dispatch::Shared, Dispatch::Table, Dispatch::Site, Dispatch::Two, Dispatch::Dispatcher})
      for (bool cached : {false, true}) stop_during_lookup(dispatch, cached);
    link_alias();
    high_targets(Dispatch::Shared, "wide_shared");
    high_targets(Dispatch::Site, "wide_site");
    high_targets(Dispatch::Two, "wide_two");
    high_targets(Dispatch::Table, "wide_inline");
    high_targets(Dispatch::Shared, "wide_fallback", true);
    high_targets(Dispatch::Site, "site_fallback", true);
    high_targets(Dispatch::Shared, "wide_census", false, true);
    replay(Dispatch::Site);
    replay(Dispatch::Two);
    replay(Dispatch::Shared);
    replay(Dispatch::Table);
    replay(Dispatch::Site, 1u << 24);
    replay(Dispatch::Two, 0x07c80000u);
    replay(Dispatch::Site, 1u << 24, false);
    replay(Dispatch::Two, 0x07c80000u, false);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "jit_indirect_exits: %s\n", e.what());
    return 1;
  }
}
