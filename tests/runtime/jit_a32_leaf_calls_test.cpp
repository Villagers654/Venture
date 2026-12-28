// SPDX-License-Identifier: GPL-3.0-or-later
// Run identical ARM and Thumb programs with and without direct leaf folding.
#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace {
using namespace Dynarmic;
using Word = std::uint32_t;
constexpr Word entry = 0x100;
constexpr Word load = 0xe5910004, add = 0xe2800001, store = 0xe5810004, ret = 0xe12fff1e;
constexpr Word tload = 0x6848, tadd = 0x3001, tstore = 0x6048, tret = 0x4770;

void require(bool ok, const char* what) {
  if (!ok) throw std::runtime_error(what);
}

struct Cpu final : A32::UserCallbacks {
  std::array<std::uint8_t, 0x4000> code{};
  std::array<Word, 8> data{};
  ExclusiveMonitor monitor{1};
  bool caller_thumb, target_thumb;
  Word site, target, stride, translated = 0;
  Word fault_pc = 0, reads = 0, writes = 0;
  bool abort_read = false, abort_write = false;
  std::unique_ptr<A32::Jit> jit;

  Cpu(bool caller, bool callee)
      : caller_thumb(caller), target_thumb(callee), site(entry + (caller ? 2 : 0)),
        target(callee ? 0x1ffe : 0x1ffc), stride(callee ? 2 : 4) {
    emit_call(site, target);
    finish_loop(site + 4);
    body({callee ? tadd : add, callee ? tret : ret});
  }

  void emit_call(Word pc, Word callee) {
    // Unaligned Thumb calls and a target that crosses a page boundary.
    if (caller_thumb) {
      const Word offset = callee - (target_thumb ? pc + 4 : (pc + 4) & ~3u);
      put(pc, 0xf000 | (offset >> 12), 2);
      put(pc + 2, (target_thumb ? 0xf800 : 0xe800) | ((offset >> 1) & 0x7ff), 2);
    } else {
      const Word offset = callee - pc - 8;
      put(pc, (target_thumb ? 0xfa000000 | ((offset & 2) << 23) : 0xeb000000) | (offset >> 2));
    }
  }
  void finish_loop(Word pc) {
    if (caller_thumb) {
      put(pc, 0x3d01, 2); // SUBS r5, #1
      put(pc + 2, 0xd000, 2); // BEQ svc
      put(pc + 4, 0xe000 | (((site - pc - 8) >> 1) & 0x7ff), 2);
      put(pc + 6, 0xdf01, 2);
    } else {
      put(pc, 0xe2555001);
      put(pc + 4, 0x1a000000 | (((site - pc - 12) >> 2) & 0xffffff));
      put(pc + 8, 0xef000001);
    }
  }
  void put(Word address, Word value, Word bytes = 4) {
    std::memcpy(code.data() + address, &value, bytes);
  }
  void body(std::initializer_list<Word> words) {
    Word p = target;
    for (Word word : words) {
      put(p, word, stride);
      p += stride;
    }
  }
  void start(bool fold, bool fast = false, bool count = false) {
    A32::UserConfig conf;
    conf.callbacks = this;
    conf.arch_version = A32::ArchVersion::v7;
    conf.global_monitor = &monitor;
    conf.enable_cycle_counting = count;
    conf.check_halt_on_memory_access = true;
    conf.block_alignment = 1;
    conf.cold_code_region = conf.compact_block_links = true;
    conf.code_cache_size = 32 * 1024 * 1024;
    conf.always_little_endian = true;
    conf.inline_leaf_calls = fold;
    if (fast) conf.fastmem_pointer = reinterpret_cast<std::uintptr_t>(data.data());
    jit = std::make_unique<A32::Jit>(conf);
  }
  Word link() const { return (site + 4) | Word(caller_thumb); }
  void reset(Word n = 1) {
    jit->Regs() = {};
    jit->Regs()[5] = n;
    jit->Regs()[15] = site;
    jit->SetCpsr(caller_thumb ? 0x30 : 0x10);
  }
  // Vary the emitted addresses without changing the measured code.
  void prefix(Word pairs) {
    if (!pairs) return;
    Word pc = 0x1000;
    jit->Regs() = {};
    jit->Regs()[15] = pc;
    jit->SetCpsr(0x10);
    while (pairs--) {
      put(pc, 0xe0822003);     // ADD r2, r2, r3
      put(pc + 4, 0xe0233002); // EOR r3, r3, r2
      pc += 8;
    }
    put(pc, 0xef000001);
    require(Has(jit->Run(), HaltReason::UserDefined1), "prefix");
  }
  void run() {
    const auto reason = jit->Run();
    require(Has(reason, HaltReason::UserDefined1), "missing stop SVC");
    require(jit->Regs()[5] == 0, "wrong loop count");
    require(bool(jit->Cpsr() & 32) == caller_thumb, "wrong return mode");
  }
  std::optional<Word> MemoryReadCode(Word pc) override {
    if (pc == fault_pc && pc) return std::nullopt;
    if (pc > code.size() - 4) return std::nullopt;
    Word result;
    std::memcpy(&result, code.data() + pc, 4);
    return result;
  }
  bool PreCodeReadHook(bool, Word pc, A32::IREmitter&) override {
    if (pc == target) ++translated;
    return true;
  }
  bool ReuseThumbHalfword() const override { return true; }
  std::uint64_t MemoryRead(Word p, std::size_t size) override {
    ++reads;
    if (abort_read || p != 4 || size != 4) jit->HaltExecution(HaltReason::MemoryAbort);
    return data[1];
  }
  void MemoryWrite(Word p, std::uint64_t v, std::size_t size) override {
    ++writes;
    if (abort_write || p != 4 || size != 4) jit->HaltExecution(HaltReason::MemoryAbort);
    else data[1] = Word(v);
  }
  void CallSVC(Word) override { jit->HaltExecution(HaltReason::UserDefined1); }
  void ExceptionRaised(Word, A32::Exception) override { jit->HaltExecution(HaltReason::UserDefined2); }
  void AddTicks(std::uint64_t) override {}
  std::uint64_t GetTicksRemaining() override { return 1000; }
};

void correctness(bool caller, bool thumb, bool fold) {
  const auto increment = thumb ? tadd : add, bx = thumb ? tret : ret;
  Cpu c(caller, thumb);
  c.start(fold);
  c.reset(8);
  c.run();
  require(c.jit->Regs()[0] == 8 && c.jit->Regs()[14] == c.link(), "wrong result or LR");
  require(c.translated == (fold ? 0u : 1u), "unexpected callee compilation");

  // Patch only the return on the next page, then only the first instruction.
  c.body({increment, increment, bx});
  c.jit->InvalidateCacheRange(c.target + c.stride, c.stride);
  c.reset();
  c.run();
  require(c.jit->Regs()[0] == 2, "stale return");
  c.body({increment + 1, increment, bx});
  c.jit->InvalidateCacheRange(c.target, 1);
  c.reset();
  c.run();
  require(c.jit->Regs()[0] == 3, "stale callee");
  c.jit->ClearCache();
  c.body({thumb ? tload : load, increment, thumb ? tstore : store, bx});
  c.data[1] = 37;
  c.reset(5);
  c.run();
  require(c.data[1] == 42 && c.reads == 5 && c.writes == 5, "memory access count or result");
  if (fold) require(c.translated == 0, "eligible memory operation did not fold");
  for (bool write : {false, true}) {
    c.abort_write = write;
    c.abort_read = !write;
    c.reset();
    c.jit->Regs()[0] = 91;
    require(Has(c.jit->Run(), HaltReason::MemoryAbort), "missing memory abort");
    require(c.jit->Regs()[15] == c.target + (write ? 2 * c.stride : 0), "imprecise PC");
    require(c.jit->Regs()[14] == c.link() && bool(c.jit->Cpsr() & 32) == thumb, "fault LR or mode");
    require(c.jit->Regs()[0] == (write ? 43u : 91u) && c.jit->Regs()[5] == 1, "fault registers");
    require(c.data[1] == 42, "fault changed store");
    c.jit->ClearHalt(HaltReason::MemoryAbort);
  }
}

void fallback(bool thumb) {
  Cpu c(thumb, thumb);
  const auto increment = thumb ? tadd : add, bx = thumb ? tret : ret;
  c.start(true);
  c.reset();
  require(Has(c.jit->Step(), HaltReason::Step), "step halt");
  require(c.jit->Regs()[0] == 0 && c.jit->Regs()[15] == c.target, "step entered callee");
  c.jit->ClearHalt(HaltReason::Step);
  c.body({increment, increment, increment, increment, bx});
  c.reset();
  c.run();
  require(c.translated == 1 && c.jit->Regs()[0] == 4, "long call folded");
  c.body({thumb ? 0x4670u : 0xe1a0000eu, bx}); // MOV r0, LR
  c.jit->ClearCache();
  c.reset();
  c.run();
  require(c.translated == 2 && c.jit->Regs()[0] == c.link(), "special register folded");
  c.jit->ClearCache();
  c.body({increment, bx});
  c.fault_pc = 0x2000;
  c.reset();
  require(Has(c.jit->Run(), HaltReason::UserDefined2), "unreadable return");
  require(c.translated == 3, "missing callee instruction folded");

  Cpu counted(thumb, thumb);
  counted.start(true, false, true);
  counted.reset();
  counted.run();
  require(counted.translated == 1, "cycle-counted call folded");

  Cpu conditional(thumb, thumb);
  if (thumb) conditional.put(conditional.site - 2, 0xbf08, 2); // IT EQ
  else conditional.code[conditional.site + 3] = 0x0b; // BLEQ
  conditional.start(true);
  for (bool taken : {false, true}) {
    conditional.reset();
    if (thumb) conditional.jit->Regs()[15] -= 2;
    if (taken) conditional.jit->SetCpsr(conditional.jit->Cpsr() | (1u << 30));
    conditional.run();
    require(conditional.jit->Regs()[0] == Word(taken), "predicated call");
    require(conditional.jit->Regs()[14] == (taken ? conditional.link() : 0u), "predicated LR");
  }
  require(conditional.translated == 1, "predicated call folded");
}

// Stop at the return address, before a loop counter can overwrite NZCV.
// Include narrow memory operations, high registers and immediate rotates.
void differential(bool thumb) {
  Cpu normal(!thumb, thumb), folded(!thumb, thumb);
  normal.start(false, true);
  folded.start(true, true);
  constexpr Word arm_ops[]{0xe20000ff, 0xe2200401, 0xe24000ff, 0xe0800002, 0xe3800b01,
                           0xe1a00002, 0xe1c00002, 0xe1e00002, 0xe30a0bbc, 0xe3410234,
                           0xe5d10004, 0xe5c10004, load, store};
  constexpr Word thumb_ops[]{0x0040, 0x0800, 0x1000, 0x1880, 0x1a80, 0x20ff, 0x30ff,
                             0x38ff, 0x4681, 0x4648, 0x7908, 0x7108, 0x8888, 0x8088};
  const auto& ops = thumb ? thumb_ops : arm_ops;
  for (Word i = 0; i < 56; ++i) {
    for (auto* cpu : {&normal, &folded}) {
      cpu->put(cpu->site + 4, thumb ? 0xef000001 : 0xdf01, thumb ? 4 : 2);
      cpu->body({ops[i % 14], ops[(i * 3 + 1) % 14], ops[(i * 11 + 6) % 14], thumb ? tret : ret});
      cpu->jit->ClearCache();
      cpu->reset(0);
      cpu->jit->SetCpsr(cpu->jit->Cpsr() | (i << 28));
      cpu->jit->Regs()[0] = i * 0x9e3779b9u;
      cpu->jit->Regs()[2] = ~i;
      cpu->jit->Regs()[9] = 0x7fffffff;
      cpu->data[1] = 0x80000000u - i;
      cpu->run();
    }
    require(normal.jit->Regs() == folded.jit->Regs(), "register mismatch");
    require(normal.jit->Cpsr() == folded.jit->Cpsr(), "flag mismatch");
    require(normal.data == folded.data, "store mismatch");
  }
  require(normal.translated == 56 && !folded.translated, "differential test path");
}

std::int64_t cpu_time() {
#ifdef CLOCK_THREAD_CPUTIME_ID
  timespec ts{};
  if (!clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts))
    return std::int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
#endif
  return -1;
}

// Compare the same executable and guest stream. Include first traversal
// and a shared callee where copying the body can increase code size.
void measure(Word layout, bool thumb, bool fold, const char* name, Word sites, bool shared,
             bool memory, bool longer = false) {
  Cpu c(thumb, thumb);
  const Word inc = thumb ? tadd : add, bx = thumb ? tret : ret;
  for (Word i = 0; i < sites; ++i) {
    const auto dest = c.target + (shared ? 0 : i * 32);
    c.emit_call(c.site + i * 4, dest);
    c.put(dest, memory ? (thumb ? tload : load) : inc, c.stride);
    if (memory || longer) {
      c.put(dest + c.stride, inc, c.stride);
      c.put(dest + 2 * c.stride, memory ? (thumb ? tstore : store) : inc, c.stride);
    }
    if (longer) c.put(dest + 3 * c.stride, inc, c.stride);
    c.put(dest + (memory ? 3 : longer ? 4 : 1) * c.stride, bx, c.stride);
  }
  c.finish_loop(c.site + sites * 4);
  c.start(fold, true);
  c.prefix(layout);
  for (int sample = -1; sample < 5; ++sample) {
    const Word n = sample < 0 ? 1 : 65536 / sites;
    c.data[1] = 0;
    c.reset(n);
    const auto start = cpu_time();
    const auto before = std::chrono::steady_clock::now();
    c.run();
    const std::chrono::duration<double, std::nano> wall = std::chrono::steady_clock::now() - before;
    const auto end = cpu_time();
    const Word calls = n * sites;
    require(c.jit->Regs()[0] == calls * (longer ? 4u : 1u), "wrong benchmark result");
    if (memory) require(c.data[1] == calls && !c.reads && !c.writes, "fastmem benchmark");
    require(bool(c.translated) == (!fold || longer || (shared && sites > 1)), "wrong benchmark path");
    std::printf("A32LEAF %s %s %u %u %d %u %.3f %.3f\n", thumb ? "thumb" : "arm", name,
                unsigned(fold), layout, sample, calls, wall.count() / calls,
                start >= 0 && end >= start ? double(end - start) / calls : -1.0);
  }
}

} // namespace

int main() {
  try {
    for (bool thumb : {false, true}) {
      for (bool caller : {false, true})
        for (bool fold : {false, true}) correctness(caller, thumb, fold);
      fallback(thumb);
      differential(thumb);
    }
    std::puts("ARM and Thumb call, interworking, invalidation, abort and fallback checks passed");
    const auto* option = std::getenv("VENTURE_JIT_INLINE_LEAVES");
    const bool fold = !option || std::string_view(option) != "0";
    for (Word layout = 0; layout < 16; ++layout) for (bool thumb : {false, true}) {
      measure(layout, thumb, fold, "add", 1, true, false);
      measure(layout, thumb, fold, "field", 1, true, true);
      measure(layout, thumb, fold, "distinct", 256, false, true);
      measure(layout, thumb, fold, "shared", 256, true, true);
      measure(layout, thumb, fold, "long", 256, false, false, true);
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "ARMv7 helper test failed: %s\n", e.what());
    return 1;
  }
}
