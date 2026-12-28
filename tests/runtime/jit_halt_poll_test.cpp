#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/frontend/A64/a64_location_descriptor.h>
#include <dynarmic/frontend/A64/translate/a64_translate.h>
#include <dynarmic/ir/basic_block.h>
#include <dynarmic/interface/profiling.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace Dynarmic;
constexpr std::uint64_t base = 0x10000;
struct Callbacks : A64::UserCallbacks {
  std::vector<std::uint32_t> words;
  A64::Jit* jit = nullptr;
  std::optional<std::uint32_t> MemoryReadCode(std::uint64_t p) override {
    if (p < base || (p - base) / 4 >= words.size() || p % 4) return {};
    return words[(p - base) / 4];
  }
  std::uint64_t MemoryRead(std::uint64_t, std::size_t) override { throw std::runtime_error("unexpected read"); }
  A64::Vector MemoryRead128(std::uint64_t) override { throw std::runtime_error("unexpected read128"); }
  void MemoryWrite(std::uint64_t, std::uint64_t, std::size_t) override { throw std::runtime_error("unexpected write"); }
  void MemoryWrite128(std::uint64_t, A64::Vector) override { throw std::runtime_error("unexpected write128"); }
  void InterpreterFallback(std::uint64_t, std::size_t) { throw std::runtime_error("unexpected fallback"); }
  void ExceptionRaised(std::uint64_t, A64::Exception) override { throw std::runtime_error("unexpected exception"); }
  void CallSVC(std::uint32_t) override { jit->HaltExecution(HaltReason::UserDefined1); }
  void AddTicks(std::uint64_t) override {}
  std::uint64_t GetTicksRemaining() override { return 1000; }
  std::uint64_t MemoryAtomic(std::uint64_t, std::size_t, A64::AtomicOp, std::uint64_t, std::uint64_t) override { throw std::runtime_error("unexpected atomic"); }
  A64::Vector MemoryAtomicCompareAndSwap128(std::uint64_t, A64::Vector, A64::Vector) override { throw std::runtime_error("unexpected atomic128"); }
  std::uint64_t GetCNTPCT() override { return 0; }
};
void require(bool ok, const char* what) { if (!ok) throw std::runtime_error(what); }
A64::UserConfig config(Callbacks& cb, bool bounded, bool cycles = false) {
  A64::UserConfig c; c.callbacks = &cb; c.enable_cycle_counting = cycles;
  c.enable_bounded_halt_polling = bounded; c.enable_register_cache = true;
  c.fastmem_pointer = 0; c.fastmem_address_space_bits = 64;
  c.silently_mirror_fastmem = false;
  c.code_cache_size = 16 * 1024 * 1024; return c;
}
void semantics(bool bounded, bool cycles) {
  Callbacks cb; cb.words.assign(1024, 0x91000421); // add x1,x1,#1
  cb.words.push_back(0xd4000021); // svc #1
  A64::Jit jit(config(cb, bounded, cycles)); cb.jit = &jit;
  jit.SetPC(base); jit.SetRegister(1, 0); jit.SetPstate(0xa0000000);
  // Cycle-counted execution may return at a cap and must resume precisely.
  for (unsigned i = 0; i < 10 && jit.GetPC() < base + 4096; ++i) jit.Run();
  if (jit.GetPC() == base + 4096) jit.Run();
  require(jit.GetRegister(1) == 1024, "straight-line register state");
  require(jit.GetPstate() == 0xa0000000, "straight-line NZCV state");
  require(jit.GetPC() == base + 4100, "straight-line exit PC");
  jit.ClearHalt(HaltReason::UserDefined1); jit.SetPC(base); jit.SetRegister(1, 9);
  jit.Step(); require(jit.GetPC() == base + 4 && jit.GetRegister(1) == 10, "single step");
  // Mutate inside a capped block, not just its entry, and invalidate it.
  jit.ClearHalt(HaltReason::Step); cb.words[700] = 0x91000821; // add x1,x1,#2
  jit.InvalidateCacheRange(base + 700 * 4, 4); jit.SetPC(base); jit.SetRegister(1, 0);
  for (unsigned i = 0; i < 10 && jit.GetPC() < base + 4096; ++i) jit.Run();
  if (jit.GetPC() == base + 4096) jit.Run();
  require(jit.GetRegister(1) == 1025, "interior invalidation");
}
A64::UserConfig loop_config(Callbacks& cb) {
  auto c = config(cb, true);
  c.cold_code_region = true;
  c.compact_block_links = true;
  c.adjacent_block_links = true;
  c.nzcv_exit_liveness = true;
  c.check_halt_on_memory_access = true;
  c.cold_memory_abort_state = A64::UserConfig::ColdAbortState::Live;
  c.block_alignment = 1;
  c.fast_dispatch_table_bits = 12;
  c.code_cache_size = 64 * 1024 * 1024;
  return c;
}

void halted(const char* name, std::vector<std::uint32_t> words, bool bounded, bool loop = false) {
  Callbacks cb;
  cb.words = std::move(words);
  A64::Jit jit(loop ? loop_config(cb) : config(cb, bounded));
  cb.jit = &jit;
  // Precompile every possible entry; the timed halt excludes first translation.
  for (std::size_t i = 0; i < cb.words.size(); ++i) require(jit.Precompile(base + i * 4), "precompile");
  jit.SetPC(base); jit.SetRegister(0, base);
  std::promise<HaltReason> result; auto ready = result.get_future();
  std::atomic<bool> running{false};
  std::thread worker([&] { running.store(true); result.set_value(jit.Run()); });
  while (!running.load()) std::this_thread::yield();
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  const auto start = std::chrono::steady_clock::now(); jit.HaltExecution(HaltReason::UserDefined2);
  if (ready.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
    // A failed halt must terminate the test rather than hang in join/destruction.
    std::fprintf(stderr, "halt timeout: %s bounded=%d\n", name, bounded); std::fflush(stderr); std::terminate();
  }
  const auto reason = ready.get(); worker.join();
  const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
  require(Has(reason, HaltReason::UserDefined2), "halt reason");
  require(jit.GetPC() >= base && jit.GetPC() < base + cb.words.size() * 4, "halt PC");
  std::printf("halt name=%s bounded=%d latency_us=%.3f\n", name, bounded, us);
}

// Small A64 hot loops. Count only the loop block, with the same bounded
// polling, memory checks and register cache on both sides.
std::size_t length = 0;
void registered(const void* begin, const void* end, std::string_view name) {
  if (!name.starts_with("a64_0000000000010000_")) return;
  const auto* body = static_cast<const std::uint8_t*>(begin);
  length = static_cast<const std::uint8_t*>(end) - body;
}
void measure_loop(const char* name, std::vector<std::uint32_t> words, std::uint64_t x0,
                  std::uint64_t x1, std::uint64_t result, std::uint32_t flags) {
  Callbacks cb;
  cb.words = std::move(words);
  cb.words.push_back(0xd4000021);  // SVC #1
  std::size_t original = 0;
  for (bool compact : {false, true}) {
    auto c = loop_config(cb);
    c.compact_loop_links = compact;
    A64::Jit jit(c);
    cb.jit = &jit;
    length = 0;
    SetCodeRegistrationCallback(registered);
    const bool compiled = jit.Precompile(base);
    SetCodeRegistrationCallback(nullptr);
    require(compiled, "loop precompile");
    require(length, "loop registration");
    if (compact) require(length < original, "expected smaller loop block");
    else original = length;
    const auto run = [&] {
      jit.ClearHalt();
      jit.SetPC(base);
      jit.SetPstate(0xa0000000);
      jit.SetRegister(0, x0);
      jit.SetRegister(1, x1);
      jit.Run();
      require(jit.GetPC() == base + cb.words.size() * 4 && jit.GetRegister(0) == result, "loop exit");
      require((jit.GetPstate() & 0xf0000000) == flags, "loop NZCV");
    };
    run();
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 2048; ++i) run();
    const auto elapsed = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
    std::printf("loop %s compact=%d bytes=%zu us=%.2f\n", name, compact, length, elapsed);
  }
}
void loop_cases() {
  constexpr std::size_t n = 4096;
  // Pointer partition scan. LDR X8, [X0], #8 / CMP X8, X1 / B.LO loop.
  std::array<std::uint64_t, n> ptrs{};
  ptrs.back() = n;
  measure_loop("partition", {0xf8408408, 0xeb01011f, 0x54ffffc3}, std::uintptr_t(ptrs.data()), n,
               std::uintptr_t(ptrs.data() + n), 0x60000000);
  // Flag search. LDRB W8, [X0], #1 / TBZ W8, #1, loop.
  std::array<std::uint8_t, n> flags{};
  flags.back() = 2;
  measure_loop("flags", {0x38401408, 0x360fffe8}, std::uintptr_t(flags.data()), 0,
               std::uintptr_t(flags.data() + n), 0xa0000000);
  // Walk the null-terminated links. LDR X0, [X0] / CBNZ X0, loop.
  for (std::size_t i = 0; i + 1 < n; ++i) ptrs[i] = std::uintptr_t(&ptrs[i + 1]);
  ptrs.back() = 0;
  measure_loop("links", {0xf9400000, 0xb5ffffe0}, std::uintptr_t(ptrs.data()), 0, 0, 0xa0000000);
  // SUBS X0, X0, #1 / B.NE loop.
  measure_loop("count", {0xf1000400, 0x54ffffe1}, n, 0, 0, 0x60000000);
}

// Test an immutable captured branch at a new code-cache offset, then modify
// an interior instruction. A fresh translation must reject the stale record.
void loop_replay() {
  Callbacks cb;
  cb.words = {0xf1000400, 0x91000421, 0x54ffffc1, 0xd4000021};  // SUBS / ADD / B.NE / SVC
  auto c = loop_config(cb);
  std::vector<std::uint8_t> record;
  c.portable_block_sink = [&](auto pc, const auto* bytes, auto size) {
    if (pc == base) record.assign(bytes, bytes + size);
  };
  {
    A64::Jit jit(c);
    require(jit.Precompile(base) && !record.empty(), "capture loop");
  }
  unsigned recompiles = 0;
  c.portable_block_sink = [&](auto pc, const auto*, auto) { recompiles += pc == base; };
  c.portable_block_source = [&](auto pc) -> std::pair<const std::uint8_t*, std::size_t> {
    if (pc == base) return {record.data(), record.size()};
    return {};
  };
  A64::Jit jit(c);
  cb.jit = &jit;
  require(jit.Precompile(base + 12), "move loop entry");
  auto execute = [&](unsigned expected) {
    jit.ClearHalt();
    jit.SetPC(base);
    jit.SetRegister(0, 9);
    jit.SetRegister(1, 0);
    jit.Run();
    require(jit.GetPC() == base + 16 && jit.GetRegister(0) == 0 && jit.GetRegister(1) == expected, "loop replay");
    require((jit.GetPstate() & 0xf0000000) == 0x60000000, "replay NZCV");
  };
  execute(9);
  require(recompiles == 0, "installed captured loop");
  cb.words[1] = 0x91000821;  // ADD X1, X1, #2
  jit.InvalidateCacheRange(base + 4, 4);
  execute(18);
  require(recompiles == 1, "recompiled changed loop");
  jit.ClearHalt();
  jit.SetPC(base + 8);
  jit.SetPstate(0);
  jit.Step();
  require(jit.GetPC() == base && jit.GetRegister(1) == 18, "loop single step");
}

// Exercise branch polarity, live flags and a loop too large for rel8.
void loop_edges() {
  Callbacks cb;
  std::array<std::uint64_t, 64> values{};
  values.back() = ~std::uint64_t(0);
  cb.words = {0xf8408408, 0xab010108, 0x54ffffc9, 0xd4000021};  // LDR / ADDS / B.LS / SVC
  A64::Jit jit(loop_config(cb));
  cb.jit = &jit;
  jit.SetPC(base);
  jit.SetRegister(0, std::uintptr_t(values.data()));
  jit.SetRegister(1, 2);
  jit.Run();
  require(jit.GetRegister(0) == std::uintptr_t(values.data() + values.size()) &&
          jit.GetRegister(8) == 1 && (jit.GetPstate() & 0xf0000000) == 0x20000000, "add carry");
  cb.words.assign(64, 0xf9400028);  // LDR X8, [X1]
  cb.words.insert(cb.words.end(), {0xf1000400, 0x54fff7e1, 0xd4000021}); // SUBS / B.NE -260 / SVC
  jit.ClearCache();
  jit.ClearHalt();
  jit.SetPC(base);
  jit.SetRegister(0, 5);
  jit.SetRegister(1, std::uintptr_t(values.data()));
  jit.Run();
  require(jit.GetRegister(0) == 0 && jit.GetRegister(8) == 0 &&
          jit.GetPC() == base + 4 * cb.words.size(), "long backedge");
}

}
int main(int argc, char** argv) {
  try {
    if (argc == 2 && std::string_view(argv[1]) == "--loops") {
      loop_cases();
      loop_replay();
      loop_edges();
      halted("CBNZ self", {0xb5000000}, true, true);
      halted("B.NE self", {0xf100001f, 0x54ffffe1}, true, true);
      return 0;
    }
    // A cap is part of the static latency bound even without a branch.
    Callbacks cb; cb.words.assign(A64::halt_polling_window_size / 4, 0xd503201f); cb.words.push_back(0xd4000021);
    IR::Block block{A64::LocationDescriptor{base, FP::FPCR{0}}};
    A64::Translate(block, A64::LocationDescriptor{base, FP::FPCR{0}}, [&](auto pc) { return cb.MemoryReadCode(pc); }, {false,false,true,true});
    require(A64::LocationDescriptor{block.EndLocation()}.PC() == base + A64::halt_polling_window_size, "translation cap");
    for (bool bounded : {false, true}) for (bool cycles : {false, true}) semantics(bounded, cycles);
    for (bool bounded : {false, true}) {
      halted("backedge", {0x14000000}, bounded);
      // Legacy indirect hits do not poll; this experiment adds the checks.
      if (bounded) for (auto [name, word] : {std::pair{"BR",0xd61f0000u}, {"RET",0xd65f0000u}, {"BLR",0xd63f0000u}})
        halted(name, {word}, true);
      for (auto [name, word] : {std::pair{"conditional-forward",0xb4000020u}, {"direct-forward",0x14000001u}, {"straight-line",0x91000421u}}) {
        std::vector<std::uint32_t> words(256, word);
        words.push_back(0x14000000u | ((-256) & 0x03ffffff));
        halted(name, std::move(words), bounded);
      }
    }
    return 0;
  } catch (const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
}
