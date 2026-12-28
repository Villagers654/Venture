// SPDX-License-Identifier: GPL-3.0-or-later
// Isolated executable. Count allocations on the translating thread without
// changing the runtime allocator or the other tests in the broad suite.
#include <dynarmic/backend/x64/portable_block.h>
#include <dynarmic/backend/x64/reg_alloc.h>
#include <dynarmic/ir/basic_block.h>
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/exclusive_monitor.h>
#include <dynarmic/interface/profiling.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <latch>
#include <memory>
#ifdef _WIN32
#include <malloc.h>
#endif
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

static thread_local std::size_t allocations;
void* operator new(std::size_t size) {
  ++allocations;
  if (auto* p = std::malloc(size ? size : 1)) return p;
  throw std::bad_alloc{};
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
// Temporary buffers can use nothrow new followed by ordinary delete.
// Keep both sides on the same allocator under sanitizers as well.
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  ++allocations;
  return std::malloc(size ? size : 1);
}
void operator delete(void* p, const std::nothrow_t&) noexcept { std::free(p); }
// Include spill chunks requested by polymorphic allocators in this
// executable's per-thread counter.
void* operator new(std::size_t size, std::align_val_t alignment) {
  ++allocations;
  const auto align = static_cast<std::size_t>(alignment);
#ifdef _WIN32
  if (auto* p = _aligned_malloc(size ? size : 1, align)) return p;
#else
  void* p = nullptr;
  if (!posix_memalign(&p, align < sizeof(void*) ? sizeof(void*) : align, size ? size : 1)) return p;
#endif
  throw std::bad_alloc{};
}
void operator delete(void* p, std::align_val_t) noexcept {
#ifdef _WIN32
  _aligned_free(p);
#else
  std::free(p);
#endif
}
void operator delete(void* p, std::size_t, std::align_val_t alignment) noexcept {
  ::operator delete(p, alignment);
}

namespace {
using namespace Dynarmic;
namespace x64 = Dynarmic::Backend::X64;
using Word = std::uint32_t;
using Address = std::uint64_t;
constexpr Address base = 0x10000000, stride = 4096;
constexpr Word ret = 0xd65f03c0, nop = 0xd503201f, add = 0x91000400, load = 0xf9400020;

void require(bool ok, const char* why) {
  if (!ok) throw std::runtime_error(why);
}

struct Cpu : A64::UserCallbacks {
  ExclusiveMonitor monitor{1};
  std::vector<Word> words;
  std::vector<std::uint8_t> last;
  bool keep = false, fail_sink = false;
  Address change = 0;
  std::size_t captures = 0, serialized = 0, rechecks = 0;
  std::unique_ptr<A64::Jit> jit;

  using Records = std::vector<std::vector<std::uint8_t>>;
  explicit Cpu(bool capture, const Records* source = nullptr, Address spacing = stride) {
    A64::UserConfig c;
    c.callbacks = this;
    c.global_monitor = &monitor;
    c.fastmem_pointer = 0;
    c.fastmem_address_space_bits = 64;
    c.silently_mirror_fastmem = false;
    c.check_halt_on_memory_access = true;
    c.cold_memory_abort_state = A64::UserConfig::ColdAbortState::Live;
    c.enable_register_cache = true;
    c.enable_cycle_counting = false;
    c.enable_bounded_halt_polling = true;
    c.cold_code_region = true;
    c.compact_block_links = true;
    c.adjacent_block_links = true;
    c.block_alignment = 1;
    c.fast_dispatch_table_bits = 16;
    c.fast_dispatch_table_pages = true;
    c.nzcv_exit_liveness = true;
    c.inline_outlined_atomics = true;
    c.code_cache_size = 64 << 20;
    if (capture) {
      c.portable_block_sink = [this](Address, const std::uint8_t* data, std::size_t n) {
        if (fail_sink) throw std::runtime_error("test sink failure");
        ++captures;
        serialized += n;
        if (keep) last.assign(data, data + n);
      };
    }
    if (source) {
      c.portable_block_source = [source, spacing](Address descriptor) {
        const auto index = (descriptor - base) / spacing;
        if (index >= source->size())
          return std::pair<const std::uint8_t*, std::size_t>{nullptr, 0};
        const auto& bytes = (*source)[index];
        return std::pair{bytes.data(), bytes.size()};
      };
    }
    jit = std::make_unique<A64::Jit>(c);
  }

  std::optional<Word> MemoryReadCode(Address pc) override {
    const auto i = (pc % stride) / 4;
    return i < words.size() ? words[i] : ret;
  }
  void MemoryReadCodeWords(Address pc, Word* out, std::size_t n) override {
    rechecks += n;
    for (std::size_t i = 0; i < n; ++i, pc += 4)
      out[i] = *MemoryReadCode(pc) ^ Word(pc == change);
  }
  Address MemoryRead(Address, std::size_t) override { throw std::runtime_error("unexpected load"); }
  void MemoryWrite(Address, Address, std::size_t) override { throw std::runtime_error("unexpected store"); }
  A64::Vector MemoryRead128(Address) override { throw std::runtime_error("unexpected vector load"); }
  void MemoryWrite128(Address, A64::Vector) override { throw std::runtime_error("unexpected vector store"); }
  Address MemoryAtomic(Address, std::size_t, A64::AtomicOp, Address, Address) override {
    throw std::runtime_error("unexpected atomic");
  }
  A64::Vector MemoryAtomicCompareAndSwap128(Address, A64::Vector, A64::Vector) override {
    throw std::runtime_error("unexpected CASP");
  }
  void CallSVC(Word) override { throw std::runtime_error("unexpected SVC"); }
  void ExceptionRaised(Address, A64::Exception) override { throw std::runtime_error("unexpected exception"); }
  void AddTicks(Address) override {}
  Address GetTicksRemaining() override { return 1000000; }
  Address GetCNTPCT() override { return 0; }
};

// Two fault paths, an embedded constant and conditional successors.
std::vector<Word> mixed() {
  return {load, add, 0xf9000420, 0xf1000442, 0x54ffff81, ret};
}
std::vector<Word> long_block() {
  std::vector<Word> code(512, nop);
  code.push_back(ret);
  return code;
}

// The branch back to the load lets the NZCV scan see the ADD again.
// The first and final reads agree. An inconsistent second observation
// must reject the block, even when it sorts after the original word.
struct ChangedProbe final : Cpu {
  unsigned visits = 0;
  ChangedProbe() : Cpu(true) {}
  std::optional<Word> MemoryReadCode(Address pc) override {
    if (pc == base + 4 && ++visits == 2) return add + (1u << 10);
    return Cpu::MemoryReadCode(pc);
  }
};

void validation() {
  {
    ChangedProbe probe;
    probe.words = mixed();
    require(probe.jit->Precompile(base), "compile changed NZCV probe");
    require(probe.visits >= 3 && probe.captures == 0, "missed change on repeated observation");
  }
  Cpu cpu(true);
  cpu.keep = true;
  cpu.words = mixed();
  require(cpu.jit->Precompile(base), "compile mixed");
  auto first = x64::DeserializePortableBlock(cpu.last);
  require(first && first->descriptor == base && !first->fastmem.empty(), "captured fastmem sites");
  require(x64::SerializePortableBlock(*first) == cpu.last, "mixed record round trip");

  x64::PortableBlockView view;
  const auto check_view = [&] {
    require(x64::DeserializePortableBlock(cpu.last, view), "borrow code");
    const auto aliases = [&](std::span<const std::uint8_t> code) {
      const auto offset = reinterpret_cast<std::uintptr_t>(code.data()) - reinterpret_cast<std::uintptr_t>(cpu.last.data());
      return code.empty() || (offset <= cpu.last.size() && code.size() <= cpu.last.size() - offset);
    };
    require(aliases(view.hot) && aliases(view.cold), "code copied outside the record");
    std::vector<std::uint8_t> encoded;
    x64::SerializePortableBlock(view, encoded);
    require(encoded == cpu.last, "view round trip");
    encoded.pop_back();
    require(!x64::DeserializePortableBlock(encoded, view), "accepted truncated record");
    require(view.hot.empty() && view.cold.empty(), "stale code after failed decode");
    require(x64::DeserializePortableBlock(cpu.last, view), "view reuse");
  };
  check_view();
  require(!view.hot.empty() && !view.cold.empty(), "expected mixed code and fault handlers");

  cpu.words = long_block();
  cpu.change = base + stride + 4 * 511;
  require(cpu.jit->Precompile(base + stride), "compile changed code");
  require(cpu.captures == 1, "late change in second chunk must reject capture");
  cpu.change = 0;
  require(cpu.jit->Precompile(base + 2 * stride), "compile long block");
  require(cpu.captures == 2, "capture after rejection");
  cpu.words = {add, ret};
  require(cpu.jit->Precompile(base + 3 * stride), "compile small");
  auto last = x64::DeserializePortableBlock(cpu.last);
  require(last && last->descriptor == base + 3 * stride, "wrong descriptor after reuse");
  require(last->fastmem.empty() && last->links.empty() && last->ranges.size() == 1, "stale metadata");
  require(last->ranges[0].first == last->descriptor && last->ranges[0].second == last->descriptor + 7, "stale range");
  require(x64::SerializePortableBlock(*last) == cpu.last, "small record round trip");
  check_view();

  cpu.words = {0xb4000040, ret, ret};  // CBZ X0, +8
  const auto pc = base + 4 * stride;
  require(cpu.jit->Precompile(pc), "compile branch");
  check_view();
  require(view.descriptor == pc && view.links.size() == 2, "missing compact exits");
  require(view.cold.empty(), "saved redundant per-JIT exit stubs");

  // A valid record from a different PC still has the same instruction bytes.
  Cpu::Records misplaced{cpu.last};
  Cpu other(true, &misplaced);
  other.words = cpu.words;
  require(other.jit->Precompile(base), "compile after descriptor mismatch");
  require(other.captures == 1, "installed code from a different PC");
}

// The FPCR mode lookup uses a RIP-relative constant. Keep the writer
// alive so the reader has a different code and constant pool address.
void restore_fpcr(bool worker) {
  Cpu writer(true);
  writer.keep = true;
  writer.words = {
      0x1e211804, 0xd51b4405,             // fdiv s4,s0,s1 / msr fpcr,x5
      0xd53b4423, 0x1e2828e6, 0xd4000021}; // mrs x3,fpsr / fadd s6,s7,s8 / svc
  const auto compiled = worker ? writer.jit->PrecompileForCache(base) : writer.jit->Precompile(base);
  require(compiled && writer.captures == 1, "capture FPCR write");
  Cpu::Records records{writer.last};
  struct Reader final : Cpu {
    using Cpu::Cpu;
    bool saw_miss = false;
    void CallSVC(Word) override {
      // While the guest is waiting, a missing idle hint should count as
      // compile work without adding an install or a translation.
      const auto previous_captures = captures;
      const auto report = x64::PortableStatsReport();
      const auto before = GetCompileTotals();
      const bool tried = jit->PrecompileIdle(base + stride);
      saw_miss = tried && GetCompileTotals().blocks == before.blocks + 1 &&
                 x64::PortableStatsReport() == report && captures == previous_captures;
      jit->HaltExecution();
    }
  } reader(true, &records);
  reader.words = writer.words;
  require(reader.jit->Precompile(base) && reader.captures == 0 && reader.rechecks, "install FPCR write");
  reader.jit->SetRegister(5, 1u << 22); // round up
  reader.jit->SetVector(0, {0x3f800000, 0});
  reader.jit->SetVector(1, {0, 0});
  reader.jit->SetVector(7, {0x3f800000, 0});
  reader.jit->SetVector(8, {0x33800000, 0});
  reader.jit->SetPC(base);
  reader.jit->Run();
  require(reader.saw_miss, "incorrect accounting for an idle cache miss");
  require(reader.jit->GetRegister(3) == 2, "installed FPCR lost divide-by-zero");
  require(reader.jit->GetVector(6)[0] == 0x3f800001, "installed FPCR control lookup");
}

// Reuse real records in another JIT. Measure installation independently
// of translation, disk I/O and dictionary compression.
void restore(const char* name, const std::vector<Word>& words) {
  constexpr unsigned n = 4096;
  Cpu::Records records(n);
  std::size_t bytes = 0;
  {
    Cpu writer(true);
    writer.keep = true;
    writer.words = words;
    for (unsigned i = 0; i < n; ++i) {
      require(writer.jit->Precompile(base + stride * i), "seed");
      require(writer.captures == i + 1, "seed missed capture");
      bytes += writer.last.size();
      records[i].swap(writer.last);
    }
  }
  Cpu reader(true, &records);
  reader.words = words;
  reader.jit->ReserveBlocks(n);
  const auto start = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < n; ++i) require(reader.jit->Precompile(base + stride * i), "install");
  const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
  require(reader.captures == 0 && reader.rechecks >= n, "expected validated installs");
  std::printf("restore case=%s blocks=%u bytes=%zu ns=%.3f\n", name, n, bytes, ns / n);
}

std::uint64_t outcome(const std::string& key) {
  const auto text = x64::PortableStatsReport();
  const auto at = text.find(key);
  require(at != std::string::npos, "missing portable outcome");
  return std::stoull(text.substr(at + key.size()));
}

// Each worker has a private JIT but installs the same guest translations.
// Measure the wall time to make all copies ready, including any contention
// in process-wide accounting. Check totals after the workers have exited.
void concurrent_restore(Address spacing) {
  constexpr unsigned n = 16384, warm = 64;
  std::vector<Word> words(stride / 4, ret);
  for (unsigned at = 0; at < stride; at += spacing) words[at / 4] = add;
  Cpu::Records records(n + warm);
  {
    Cpu writer(true);
    writer.words = words;
    writer.keep = true;
    writer.jit->ReserveBlocks(records.size());
    for (unsigned i = 0; i < records.size(); ++i) {
      require(writer.jit->Precompile(base + spacing * i) && writer.captures == i + 1, "seed parallel installs");
      records[i].swap(writer.last);
    }
  }
  for (unsigned count : {1u, 2u, 4u}) {
    std::array<std::unique_ptr<Cpu>, 4> cpus;
    for (unsigned k = 0; k < count; ++k) {
      cpus[k] = std::make_unique<Cpu>(true, &records, spacing);
      auto& reader = *cpus[k];
      reader.words = words;
      reader.jit->ReserveBlocks(records.size());
      for (unsigned i = 0; i < warm; ++i)
        require(reader.jit->Precompile(base + spacing * i), "warm parallel installs");
    }
    std::latch ready(count), start(1);
    std::array<std::exception_ptr, 4> errors{};
    std::array<std::jthread, 4> threads;
    try {
      for (unsigned k = 0; k < count; ++k) {
        threads[k] = std::jthread([&, k] {
          ready.count_down();
          start.wait();
          try {
            for (unsigned i = warm; i < n + warm; ++i)
              require(cpus[k]->jit->Precompile(base + spacing * i), "parallel install");
          } catch (...) {
            errors[k] = std::current_exception();
          }
        });
      }
    } catch (...) {
      start.count_down();
      throw;
    }
    ready.wait();
    const auto installs = outcome(", installed ");
    const auto before = GetCompileTotals();
    const auto begin = std::chrono::steady_clock::now();
    start.count_down();
    for (unsigned k = 0; k < count; ++k) threads[k].join();
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - begin).count();
    const auto after = GetCompileTotals();
    for (unsigned k = 0; k < count; ++k) {
      if (errors[k]) std::rethrow_exception(errors[k]);
      require(cpus[k]->captures == 0 && cpus[k]->rechecks >= n + warm, "parallel source rejected");
    }
    require(outcome(", installed ") - installs == n * count, "lost install counters");
    require(after.blocks - before.blocks == n * count && after.ns > before.ns, "lost compile totals");
    std::printf("restore_workers case=%s%u blocks=%u ns=%.3f\n", spacing == stride ? "sparse" : "dense",
                count, n * count, ns / (n * count));
  }
}

// Turn over more workers than the number of statistics slots. Keep the
// totals from exited workers, including nested compilations.
void worker_turnover() {
  const auto before = GetCompileTotals();
  const auto captures = outcome(", captured ");
  constexpr unsigned waves = 17, workers = 4, repeats = 200;
  for (unsigned wave = 0; wave < waves; ++wave) {
    std::array<std::jthread, workers> batch;
    for (auto& t : batch) {
      t = std::jthread([] {
        for (unsigned i = 0; i < repeats; ++i) {
          CompileTimingScope outer(base, false, base);
          CompileTimingScope inner(base + 4, false, base + 4);
          x64::PortableStat("captured");
        }
      });
    }
  }
  const auto after = GetCompileTotals();
  constexpr unsigned count = waves * workers * repeats;
  require(after.blocks - before.blocks == 2 * count && after.ns > before.ns, "lost nested totals");
  require(outcome(", captured ") - captures == count, "lost retired workers");
}

// Record both arms and the join in a worker, install them in a live
// JIT, then invalidate just one arm. Both outgoing links must survive.
void restore_worker_links() {
  constexpr Word svc = 0xd4000021;
  // Portable blocks identify devirtualized callbacks in the host module.
  // Match the runtime, where all JITs use the same callback implementation.
  struct PathCpu final : Cpu {
    using Cpu::Cpu;
    unsigned calls = 0;
    void CallSVC(Word) override {
      ++calls;
      jit->HaltExecution();
    }
  };
  PathCpu writer(true);
  writer.words = {
      0xb4000080,              // cbz x0, +16
      0xd28000e1, 0x14000004,  // mov x1, #7 / b +16
      nop,
      0xd2800121, 0x14000001,  // mov x1, #9 / b +4
      svc};
  writer.keep = true;
  // Unlinked jumps must land at the start of the exit stub, even if
  // a subsequent link can skip a same-function profiling prefix. Cover
  // Jg, Jz and the fast JMP with and without compact exits.
  for (bool compact : {false, true}) {
    for (unsigned mode : {0u, 1u, 2u}) {
      PathCpu profiled(false);
      profiled.words = writer.words;
      A64::UserConfig c;
      c.callbacks = &profiled;
      c.global_monitor = &profiled.monitor;
      c.cold_code_region = c.compact_block_links = compact;
      c.enable_cycle_counting = mode == 0;
      c.enable_bounded_halt_polling = mode == 2;
      c.profile_function_links = true;
      c.profile_cookie = [](Address pc) -> Word { return pc < base + 16 ? 1 : 2; };
      c.code_cache_size = 64 << 20;
      profiled.jit = std::make_unique<A64::Jit>(c);
      require(profiled.jit->Precompile(base), "profiled source");
      for (unsigned i = 0; i < 6; ++i) {
        if (i == 4) profiled.jit->InvalidateCacheRange(base + 4, 16);
        profiled.jit->SetRegister(0, i & 1);
        profiled.jit->SetRegister(1, 0);
        profiled.jit->SetPC(base);
        profiled.jit->Run();
        require(profiled.calls == i + 1 && profiled.jit->GetRegister(1) == (i & 1 ? 7 : 9),
                "profiled exit");
        require(profiled.jit->GetProfileCookie() == 2, "cross-function cookie");
      }
    }
  }

  Cpu::Records records(writer.words.size());
  for (unsigned i : {0u, 1u, 4u, 6u}) {
    require(writer.jit->PrecompileForCache(base + 4 * i) && !writer.last.empty(), "capture worker path");
    records[i].swap(writer.last);
  }
  PathCpu reader(true, &records, 4);
  reader.words = writer.words;
  for (unsigned i : {0u, 6u, 4u, 1u})
    require(reader.jit->Precompile(base + 4 * i), "install worker path");
  const auto run = [&](Address condition, Address expected) {
    const auto calls = reader.calls;
    reader.jit->SetRegister(0, condition);
    reader.jit->SetRegister(1, 0);
    reader.jit->SetPC(base);
    reader.jit->Run();
    require(reader.calls == calls + 1 && reader.jit->GetRegister(1) == expected, "worker branch result");
  };
  run(0, 9);
  run(1, 7);
  require(!reader.captures && reader.rechecks, "worker path recompiled");
  reader.words[1] = 0xd2800161; // mov x1, #11
  reader.jit->InvalidateCacheRange(base + 4, 4);
  run(1, 11);
  run(0, 9);
  require(reader.captures != 0, "accepted stale arm");

  // A cache hit still installs a live block. Both arms jump to the
  // same target. Grow the link map between them and reuse the same
  // addresses after a clear so stale node pointers are observable.
  reader.words = writer.words;
  const auto captures = reader.captures;
  for (unsigned n : {64u, 4096u, 8192u}) {
    reader.jit->ClearCache();
    require(reader.jit->PrecompileForCache(base + 4), "source hit");
    const auto before = GetCompileTotals().blocks;
    require(reader.jit->Precompile(base + 4) && GetCompileTotals().blocks == before, "lost cached block");
    reader.jit->ReserveBlocks(n);
    for (unsigned i : {4u, 6u, 0u})
      require(reader.jit->Precompile(base + 4 * i), "restore after reserve");
    run(0, 9);
    run(1, 7);
    require(reader.captures == captures, "unexpected translation after clear");
  }
}

// Exercise inline and overflowing handler storage. Each access needs
// independently recoverable fastmem state in both the live and saved block.
std::vector<Word> transfers(unsigned count) {
  std::vector<Word> words;
  for (unsigned i = 0; i < count; ++i) {
    words.push_back(load | (i << 10));        // ldr x0, [x1, #8*i]
    words.push_back(add);                     // add x0, x0, #1
    words.push_back(0xf9000020 | (i << 10));  // str x0, [x1, #8*i]
  }
  words.push_back(ret);
  return words;
}

// Alternate immediate, byte-indexed and two scaled addresses. The
// running sum also uses a shifted add independently of the memory folds.
std::vector<Word> indexed_transfers(unsigned count) {
  std::vector<Word> words;
  for (unsigned i = 0; i < count; ++i) {
    switch (i % 4) {
    case 0: words.insert(words.end(), {0xf8627820, add, 0xf8227820}); break;  // x0, [x1, x2, lsl #3]
    case 1: words.insert(words.end(), {0xf8636820, add, 0xf8236820}); break;  // x0, [x1, x3]
    case 2: words.insert(words.end(), {0xb8657820, add, 0xb8257820}); break;  // w0, [x1, x5, lsl #2]
    case 3: words.insert(words.end(), {load | (i << 10), add, 0xf9000020 | (i << 10)}); break;
    }
    words.push_back(0x8b020884);  // add x4, x4, x2, lsl #2
    words.push_back(0x91000442);  // add x2, x2, #1
    words.push_back(0x91002063);  // add x3, x3, #8
    words.push_back(0x910008a5);  // add x5, x5, #2
  }
  words.push_back(ret);
  return words;
}

void memory_roundtrip(bool indexed = false) {
  struct MemoryCpu final : Cpu {
    using Cpu::Cpu;
    unsigned calls = 0;
    void CallSVC(Word) override {
      ++calls;
      jit->HaltExecution();
    }
  };
  const unsigned count = indexed ? 96 : 16;
  std::vector<Address> values(count);
  MemoryCpu writer(true);
  writer.keep = true;
  writer.words = indexed ? indexed_transfers(count) : transfers(count);
  writer.words.back() = 0xd4000021;  // svc #1
  require(writer.jit->PrecompileForCache(base) && !writer.last.empty(), "capture transfers");
  Cpu::Records records{writer.last};
  MemoryCpu reader(true, &records);
  reader.words = writer.words;
  for (unsigned i = 1; i <= 3; ++i) {
    if (i == 2) reader.jit->ClearCache();
    reader.jit->SetRegister(1, reinterpret_cast<Address>(values.data()));
    if (indexed)
      for (unsigned reg : {2u, 3u, 4u, 5u}) reader.jit->SetRegister(reg, 0);
    reader.jit->SetPC(base);
    reader.jit->Run();
    require(reader.calls == i && !reader.captures && reader.rechecks, "restore transfers");
    for (auto value : values) require(value == i, "lost a transfer");
    if (indexed)
      require(reader.jit->GetRegister(4) == 2 * count * (count - 1), "lost a scaled add");
  }
}

// Use the allocator's public slot operations to isolate alias ownership
// from instruction selection. Alternate insertion order, swap two occupied
// slots, transfer a group to an empty slot and reuse all the old values.
void aliases(unsigned depth) {
  using x64::HostLoc;
  using x64::HostLocInfo;
  IR::Block block{IR::LocationDescriptor{base}};
  std::vector<IR::Inst*> values;
  for (unsigned i = 0; i < depth + 2; ++i)
    values.push_back(&*block.AppendNewInst(IR::Opcode::ZeroVector, {}));
  const unsigned rounds = 131072 / depth;
  const auto before = allocations;
  const auto start = std::chrono::steady_clock::now();
  for (unsigned round = 0; round < rounds; ++round) {
    HostLocInfo a, b;
    auto* single = values[depth];
    auto* missing = values.back();
    for (unsigned i = 0; i < depth; ++i)
      a.AddValue(HostLoc::XMM0, values[round & 1 ? i : depth - i - 1]);
    b.AddValue(HostLoc::XMM1, single);
    std::swap(a, b);
    a.UpdateHints(HostLoc::XMM0);
    b.UpdateHints(HostLoc::XMM1);
    require(a.ContainsValue(single) && !b.ContainsValue(single), "lost swapped alias");
    require(!b.ContainsValue(missing) && !a.ContainsValue(values.front()), "stale alias");
    require(b.ContainsValue(values.front()) && b.ContainsValue(values[depth / 2]) &&
            b.ContainsValue(values[depth - 1]), "truncated aliases");
    auto moved = std::exchange(b, {});
    moved.UpdateHints(HostLoc::XMM2);
    require(b.IsReleased() && !b.ContainsValue(values.front()), "move retained aliases");
    for (unsigned i = 0; i < depth; ++i)
      require(values[i]->host_location == static_cast<unsigned>(HostLoc::XMM2), "stale location");
    moved.ReleaseAll();
    a.ReleaseAll();
    require(moved.IsReleased() && !moved.ContainsValue(values.back()) && a.IsReleased(), "release");
    moved.AddValue(HostLoc::XMM3, values.front());
    require(moved.ContainsValue(values.front()) && !moved.ContainsValue(values[1]), "reused previous chain");
  }
  const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
  const auto count = allocations - before;
  std::printf("aliases depth=%u slot=%zu inst=%zu n=%u allocations=%zu ns=%.3f\n",
              depth, sizeof(HostLocInfo), sizeof(IR::Inst), rounds, count, ns / rounds);
  require(!count, "allocated alias storage");
}

void worker_policy() {
  Cpu ordinary(false);
  ordinary.words = {add, ret};
  require(ordinary.jit->PrecompileForCache(base), "no portable sink");
  const auto before = GetCompileTotals().blocks;
  require(ordinary.jit->Precompile(base) && GetCompileTotals().blocks == before, "ordinary precompile fallback");
  ChangedProbe changed;
  changed.words = mixed();
  require(changed.jit->PrecompileForCache(base) && changed.visits >= 3 && !changed.captures, "accepted changed capture");
  require(changed.jit->Precompile(base) && changed.captures == 1, "published rejected block");

  Cpu failed(true);
  failed.words = mixed();
  failed.fail_sink = true;
  try {
    failed.jit->PrecompileForCache(base);
    require(false, "lost sink error");
  } catch (const std::runtime_error& error) {
    require(std::string_view(error.what()) == "test sink failure", "wrong sink error");
  }
  failed.fail_sink = false;
  require(failed.jit->Precompile(base) && failed.captures == 1, "failed worker retry");
  require(failed.jit->Precompile(base) && failed.captures == 1, "worker mode survived exception");
}

// Background workers save translations for other JITs. Include blocks
// with compact links and fastmem recovery, then check the emitted record.
void producer(const char* name, const std::vector<Word>& words, unsigned n) {
  Cpu worker(true);
  worker.words = words;
  worker.keep = true;
  Address pc = base;
  for (unsigned i = 0; i < 64; ++i, pc += stride)
    require(worker.jit->PrecompileForCache(pc), "worker warmup");
  auto first = worker.last;
  worker.captures = worker.serialized = worker.rechecks = 0;
  worker.keep = false;
  const auto before = allocations;
  const auto start = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < n; ++i, pc += stride)
    require(worker.jit->PrecompileForCache(pc), "worker precompile");
  const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
  const auto count = allocations - before;
  require(worker.captures == n && worker.rechecks >= n, "incomplete worker capture");
  // A live entry and two exit table entries would allocate once each.
  if (std::string_view(name) == "two-exits" && std::getenv("VENTURE_JIT_CHECK_ALLOC_SCOPE"))
    require(count < 2 * n, "retained live patch tables for a disk-only block");
  // Keep room for ABI differences while rejecting the old per-access
  // function allocations. Check counts, never timing on a loaded runner.
  if (std::string_view(name) == "pairs-2")
    require(count < 4 * n, "small handler queue spilled repeatedly");
  if (std::string_view(name) == "pairs-16")
    require(count < 32 * n, "allocated a function per memory access");
  std::printf("producer case=%s blocks=%u allocations=%zu bytes=%zu ns=%.3f\n",
              name, n, count, worker.serialized, ns / n);

  Cpu live(true);
  live.keep = true;
  live.words = words;
  const auto probe = base + 63 * stride;
  require(live.jit->Precompile(probe), "live capture");
  const auto difference = x64::ComparePortableBlocks(live.last, first);
  require(difference.empty(), difference.c_str());
  worker.keep = true;
  require(worker.jit->Precompile(probe), "publish worker block");
  require(worker.captures == n + 1, "worker published executable code");
  require(worker.jit->Precompile(probe) && worker.captures == n + 1, "live code was not reused");
}

std::size_t measure(const char* name, const std::vector<Word>& words, bool capture, unsigned n) {
  Cpu cpu(capture);
  cpu.words = words;
  cpu.jit->ReserveBlocks(n + 64);
  Address pc = base;
  for (unsigned i = 0; i < 64; ++i, pc += stride) require(cpu.jit->Precompile(pc), "warmup");
  cpu.captures = cpu.serialized = cpu.rechecks = 0;
  const auto before = allocations;
  const auto start = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < n; ++i, pc += stride) require(cpu.jit->Precompile(pc), "precompile");
  const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
  const auto count = allocations - before;
  require(cpu.captures == (capture ? n : 0), "incomplete capture");
  require(capture ? cpu.rechecks >= n && cpu.serialized > n : !cpu.rechecks, "unexpected rechecks");
  std::printf("capture case=%s enabled=%u blocks=%u allocations=%zu bytes=%zu words=%zu ns=%.3f\n",
              name, unsigned(capture), n, count, cpu.serialized, cpu.rechecks, ns / n);
  return count;
}
} // namespace

int main(int argc, char** argv) {
  try {
    if (argc == 2 && std::string_view(argv[1]) == "--aliases") {
      for (unsigned depth : {1u, 2u, 4u, 8u, 16u, 32u, 64u, 257u}) aliases(depth);
      return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--folds") {
      memory_roundtrip(true);
      for (unsigned count : {4u, 16u, 48u, 96u}) {
        const auto words = indexed_transfers(count);
        const auto name = "folds-" + std::to_string(count);
        const unsigned n = 6144 / count;
        measure(name.c_str(), words, false, n);
        measure(name.c_str(), words, true, n);
        producer(name.c_str(), words, n);
      }
      return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--memory") {
      memory_roundtrip();
      for (unsigned count : {1u, 2u, 8u, 16u, 32u, 64u, 128u}) {
        const auto words = transfers(count);
        const auto name = "pairs-" + std::to_string(count);
        const unsigned n = count <= 2 ? 2048 : count <= 16 ? 512 : 8192 / count;
        measure(name.c_str(), words, false, n);
        measure(name.c_str(), words, true, n);
        producer(name.c_str(), words, n);
      }
      return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--worker") {
      restore_fpcr(true);
      restore_worker_links();
      worker_policy();
      producer("return", {add, ret}, 8192);
      producer("two-exits", {0xb4000040, ret, ret}, 8192);
      producer("mixed", mixed(), 4096);
      producer("long", long_block(), 512);
      return 0;
    }
    validation();
    restore_fpcr(false);
    restore("return", {add, ret});
    restore("two-exits", {0xb4000040, ret, ret});
    restore("mixed", mixed());
    concurrent_restore(stride);
    concurrent_restore(32);
    worker_turnover();
    const auto blocks = GetCompileTotals().blocks;
    constexpr unsigned reads = 65536;
    const auto start = std::chrono::steady_clock::now();
    std::uint64_t sum = 0;
    for (unsigned i = 0; i < reads; ++i) sum += GetCompileTotals().blocks;
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    require(sum == reads * blocks, "unstable totals");
    std::printf("restore_workers case=poll blocks=%u ns=%.3f\n", reads, ns / reads);
    std::array<std::size_t, 3> off{};
    for (bool capture : {false, true}) {
      const auto small = measure("return", {add, ret}, capture, 4096);
      measure("two-exits", {0xb4000040, ret, ret}, capture, 4096);
      const auto branch = measure("mixed", mixed(), capture, 2048);
      const auto large = measure("long", long_block(), capture, 256);
      if (!capture) {
        off = {small, branch, large};
      } else {
        // Allow capacity growth. Reject even one extra allocation per
        // translation in steady state, independent of host speed.
        require(small < off[0] + 4096, "per-block allocations on short captures");
        require(branch < off[1] + 2048, "per-block allocations on mixed captures");
        require(large < off[2] + 256, "per-block allocations on long captures");
      }
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "jit_capture failed: %s\n", e.what());
    return 1;
  }
}
