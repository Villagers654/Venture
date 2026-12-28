// SPDX-License-Identifier: GPL-3.0-or-later
// Translate fresh A64 blocks on x64 and ARM64. Time compilation independently of JIT
// construction, guest execution, portable publication and cache hits.
#include <dynarmic/interface/profiling.h>
#include <dynarmic/ir/microinstruction.h>
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <ctime>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace Dynarmic;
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
  std::size_t reads = 0;
  std::unique_ptr<A64::Jit> jit;

  explicit Cpu(A64::UserConfig::ColdAbortState mode = A64::UserConfig::ColdAbortState::Live, bool fastmem = true) {
    A64::UserConfig c;
    c.callbacks = this;
    c.global_monitor = &monitor;
    if (fastmem) c.fastmem_pointer = 0;
    c.fastmem_address_space_bits = 64;
    c.silently_mirror_fastmem = false;
    c.check_halt_on_memory_access = true;
    c.cold_memory_abort_state = mode;
    c.enable_register_cache = fastmem;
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
    c.unsafe_optimizations = true;
    c.optimizations |= OptimizationFlag::Unsafe_IgnoreGlobalMonitor;
    c.optimizations |= OptimizationFlag::Unsafe_InaccurateNaN;
    jit = std::make_unique<A64::Jit>(c);
  }

  std::optional<Word> MemoryReadCode(Address pc) override {
    ++reads;
    const auto i = (pc % stride) / 4;
    return i < words.size() ? words[i] : ret;
  }
  // The JIT can bind the memory handlers during construction.
  unsigned access{}, fail{};
  Address MemoryRead(Address, std::size_t) override {
    if (!fail) throw std::runtime_error("unexpected load");
    if (++access == fail) jit->HaltExecution(HaltReason::MemoryAbort);
    return access;
  }
  void MemoryWrite(Address, Address, std::size_t) override { throw std::runtime_error("unexpected store"); }
  A64::Vector MemoryRead128(Address) override { throw std::runtime_error("unexpected vector load"); }
  void MemoryWrite128(Address, A64::Vector) override { throw std::runtime_error("unexpected vector store"); }
  Address MemoryAtomic(Address, std::size_t, A64::AtomicOp, Address, Address) override {
    throw std::runtime_error("unexpected atomic");
  }
  A64::Vector MemoryAtomicCompareAndSwap128(Address, A64::Vector, A64::Vector) override {
    throw std::runtime_error("unexpected CASP");
  }
  void CallSVC(Word) override {
    if (!fail) throw std::runtime_error("unexpected SVC");
    jit->HaltExecution(HaltReason::UserDefined1);
  }
  void ExceptionRaised(Address, A64::Exception) override { throw std::runtime_error("unexpected exception"); }
  void AddTicks(Address) override {}
  Address GetTicksRemaining() override { return 1000000; }
  Address GetCNTPCT() override { return 0; }
};

// Cycle among destinations to retain independent chains, including callers
// with a mix of scalar and full-width uses of the same vector register.
std::vector<Word> chain(Word a, Word b, unsigned n) {
  std::vector<Word> w;
  for (unsigned i = 0; i < n; ++i) {
    const auto d = i % 15, m = d + 16;
    w.push_back((i & 1 ? b : a) | d | (d << 5) | (m << 16));
  }
  w.push_back(ret);
  return w;
}

std::int64_t cpu_time() {
#ifdef CLOCK_THREAD_CPUTIME_ID
  timespec t{};
  if (!clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t))
    return std::int64_t(t.tv_sec) * 1'000'000'000 + t.tv_nsec;
#endif
  return -1;
}

unsigned blocks = 0;
std::vector<std::uint64_t> history;
void remember(std::uint64_t descriptor) noexcept {
  if (history.size() < history.capacity()) history.push_back(descriptor);
}
std::array<std::uint64_t, compile_phase_count> totals{};
void record(const CompileTiming& t) noexcept {
  blocks += t.completed;
  for (std::size_t i = 0; i < totals.size(); ++i) totals[i] += t.phase_ns[i];
}
void measure(Cpu& cpu, const char* name, std::vector<Word> words, unsigned count, bool phases, bool hints = false) {
  cpu.jit->ClearCache();
  cpu.words = std::move(words);
  cpu.jit->ReserveBlocks(count + 64);
  Address pc = base;
  for (unsigned i = 0; i < 64; ++i, pc += stride) require(cpu.jit->Precompile(pc), "warm up");
  cpu.reads = blocks = 0;
  totals = {};
  history.clear();
  history.reserve(count + 1);
  SetCompiledBlockCallback(hints ? remember : nullptr);
  SetCompileTimingCallback(phases ? record : nullptr);
  const auto before = cpu_time();
  const auto start = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < count; ++i, pc += stride) require(cpu.jit->Precompile(pc), "precompile");
  const auto wall = std::chrono::steady_clock::now() - start;
  const auto after = cpu_time();
  SetCompileTimingCallback(nullptr);
  SetCompiledBlockCallback(nullptr);
  require(history.size() == (hints ? count : 0), "descriptor count");
  for (unsigned i = 0; i < history.size(); ++i)
    require(history[i] == base + (64 + i) * stride, "wrong block descriptor");
  const auto reads = cpu.reads;
  require(reads >= count * cpu.words.size(), "short block");
  require(blocks == (phases ? count : 0), "missing compilation");
  for (unsigned i = 0; i < count; ++i)
    require(cpu.jit->Precompile(base + (64 + i) * stride), "reuse");
  require(cpu.reads == reads, "compiled twice");
  const auto ns = std::chrono::duration<double, std::nano>(wall).count() / count;
  const auto cpu_ns = before >= 0 && after >= before ? double(after - before) / count : -1.;
  std::printf("cold case=%s phases=%d n=%u words=%zu reads=%zu ns=%.2f cpu_ns=%.2f", name, int(phases), count,
              cpu.words.size(), reads, ns, cpu_ns);
  if (phases) for (std::size_t i = 0; i < totals.size(); ++i)
    if (totals[i]) std::printf(" %s=%llu", compile_phase_names[i].data(),
                              static_cast<unsigned long long>(totals[i] / count));
  std::puts("");
}

// A setter can move to a fault exit only if its value is still live
// there. Exercise an inserted X to W conversion, repeated scalar writes,
// the high bit of the vector mask and a write that stays past its last use.
void check_aborts(bool fastmem) {
  using Cold = A64::UserConfig::ColdAbortState;
  constexpr Address value = 0x1234567812345678, next = Word(value) + 1;
  constexpr A64::Vector vector{0xfedcba9876543210, 0x7ff80000deadbeef};
  constexpr std::array<unsigned, 4> loads{2, 4, 6, 10};
  for (const auto mode : {Cold::Off, Cold::Live, Cold::All}) {
    Cpu cpu(mode, fastmem);
    cpu.words = {
        0xaa0303e2, 0x4ea11c3f,             // mov x2,x3 / mov v31.16b,v1.16b
        0xf9400026, 0x11000442,             // ldr x6,[x1] / add w2,w2,#1
        0xf9400026, 0x9100245d,             // ldr x6,[x1] / add x29,x2,#9
        0xf9400026, 0x4ebf1fe0,             // ldr x6,[x1] / mov v0.16b,v31.16b
        0x6e3f1fff, 0xd2824682,             // eor v31.16b,v31.16b,v31.16b / mov x2,#0x1234
        0xf9400026, 0xd4000001};            // ldr x6,[x1] / svc
    auto& jit = *cpu.jit;
    for (unsigned fail = 1; fail <= loads.size() + 1; ++fail) {
      cpu.access = 0;
      cpu.fail = fail;
      jit.ClearHalt(HaltReason::MemoryAbort);
      jit.SetRegister(1, 0x1000);
      jit.SetRegister(2, 0);
      jit.SetRegister(3, value);
      jit.SetRegister(29, 0);
      jit.SetVector(0, {});
      jit.SetVector(1, vector);
      jit.SetVector(31, {});
      jit.SetPC(base);
      const auto halt = jit.Run();
      if (fail <= loads.size()) {
        require(Has(halt, HaltReason::MemoryAbort) && cpu.access == fail, "wrong abort");
        require(jit.GetPC() == base + 4 * loads[fail - 1], "abort pc");
      } else {
        require(Has(halt, HaltReason::UserDefined1) && cpu.access == loads.size(), "normal completion");
      }
      require(jit.GetRegister(2) == (fail == 1 ? value : fail < 4 ? next : 0x1234), "abort X2");
      require(jit.GetRegister(29) == (fail < 3 ? 0 : next + 9), "abort X29");
      require(jit.GetVector(31) == (fail < 4 ? vector : A64::Vector{}), "abort Q31");
      require(jit.GetVector(0) == (fail < 4 ? A64::Vector{} : vector), "abort Q0");
    }
  }
}

// The optimizer can forward a chain of Identity nodes to either a real
// producer or a constant. Count direct edges only in the first case.
void check_ir_uses() {
  using namespace Dynarmic::IR;
  Inst sum{Opcode::Add32};
  sum.SetArg(0, Value{Word(5)});
  sum.SetArg(1, Value{Word(6)});
  sum.SetArg(2, Value{false});
  Inst a{Opcode::Identity}, b{Opcode::Identity};
  a.SetArg(0, Value{&sum});
  b.SetArg(0, Value{&a});
  Inst user{Opcode::ZeroExtendWordToLong};
  user.SetArg(0, Value{&b});
  require(sum.UseCount() == 1 && a.UseCount() == 1 && b.UseCount() == 1, "producer edges");
  user.SetArg(0, Value{&sum});
  require(sum.UseCount() == 2 && !b.HasUses(), "rewritten edge");
  b.Invalidate();
  a.Invalidate();
  require(!a.HasUses() && sum.UseCount() == 1, "released identities");

  a.ReplaceUsesWith(Value{Word(7)});
  b.ReplaceUsesWith(Value{&a});
  user.SetArg(0, Value{&b});
  require(!sum.HasUses() && !a.HasUses() && !b.HasUses(), "constant counted as producer");
  user.Invalidate();
  b.Invalidate();
  a.Invalidate();
  require(!a.HasUses() && !b.HasUses(), "constant use underflow");

  Inst carry{Opcode::GetCarryFromOp}, overflow{Opcode::GetOverflowFromOp};
  carry.SetArg(0, Value{&sum});
  overflow.SetArg(0, Value{&sum});
  require(sum.UseCount() == 2 && sum.GetAssociatedPseudoOperation(overflow.GetOpcode()) == &overflow, "flags attached");
  carry.Invalidate();
  require(sum.UseCount() == 1 && sum.GetAssociatedPseudoOperation(overflow.GetOpcode()) == &overflow, "flag list");
  overflow.Invalidate();
  require(!sum.HasUses() && !sum.HasAssociatedPseudoOperation(), "flags detached");
}

void check_completion() {
  // A failed inner compile leaves the outer marker intact. Only completed
  // descriptors, with every high mode bit preserved, enter the history.
  std::atomic<std::uint64_t> marker{7};
  history.clear();
  history.reserve(3);
  SetCompileMarker(&marker);
  SetCompiledBlockCallback(remember);
  const auto before = GetCompileTotals();
  constexpr std::uint64_t outer = 0x1400000010000000ull;
  {
    CompileTimingScope parent(base, false, outer);
    require(marker.load() == (base | 1), "missing parent marker");
    {
      CompileTimingScope failed(base + 4, false, base + 4);
      require(marker.load() == (base + 5), "missing nested marker");
    }
    require(marker.load() == (base | 1), "lost parent marker");
    {
      CompileTimingScope done(0, true, 0);
      done.Complete();
    }
    parent.Complete();
  }
  const auto after = GetCompileTotals();
  SetCompiledBlockCallback(nullptr);
  SetCompileMarker(nullptr);
  require(marker.load() == 7, "leaked compile marker");
  require(after.blocks == before.blocks + 3 && after.ns >= before.ns, "session counts");
  require(history.size() == 2 && !history[0] && history[1] == outer, "nested history");
}

// Sequential loads and stores with narrow and wide sets of live registers.
// In the narrow case each write displaces an earlier value an abort may need.
std::vector<Word> memory_chain(bool vectors, bool wide) {
  std::vector<Word> words;
  for (unsigned i = 0; i < 12; ++i) {
    const unsigned reg = vectors ? 31 - (wide ? i : 0) : 2 + (wide ? i : 0);
    words.push_back((vectors ? 0x3dc00020u : 0xf9400020u) | (i << 10) | reg);
    words.push_back((vectors ? 0x3d800020u : 0xf9000020u) | ((i + 16) << 10) | reg);
  }
  words.push_back(ret);
  return words;
}

// Give each destination many callers, with half compiled before the
// target. Retire callers and targets separately, then reuse code addresses.
void check_relink() {
  Cpu cpu;
  auto& jit = *cpu.jit;
  cpu.fail = 1;  // Let the terminating SVC stop Run.
  constexpr Word sources = 64, target = 512, other = 520;
  cpu.words.resize(other + 2, nop);
  for (Word i = 0; i < sources; ++i) {
    cpu.words[2 * i] = 0xb4000001 | ((target - 2 * i) << 5);   // cbz x1,target
    cpu.words[2 * i + 1] = 0x14000000 | (other - 2 * i - 1);  // b other
  }
  cpu.words[target + 1] = cpu.words[other + 1] = 0xd4000001;
  for (Word round = 1; round <= 6; ++round) {
    const auto first = round % 3 + 1, second = round + 7;
    cpu.words[target] = 0x91000000 | (first << 10);  // add x0,x0,#imm
    cpu.words[other] = 0x91000000 | (second << 10);
    if (round == 1 || round == 4) {
      jit.ClearCache();
      for (Word i = 0; i < sources / 2; ++i)
        require(jit.Precompile(base + 8 * i), "compile source");
    } else {
      jit.InvalidateCacheRange(base + 4 * target, 4);
      jit.InvalidateCacheRange(base + 4 * other, 4);
      jit.InvalidateCacheRange(base + 8 * round, 8);
    }
    require(jit.Precompile(base + 4 * target), "compile destination");
    for (Word i = 0; i < sources; ++i) {
      for (Word arm : {0u, 1u}) {
        jit.ClearHalt(HaltReason::UserDefined1);
        jit.SetRegister(0, i);
        jit.SetRegister(1, arm);
        jit.SetPC(base + 8 * i);
        require(Has(jit.Run(), HaltReason::UserDefined1), "branch halt");
        require(jit.GetRegister(0) == i + (arm ? second : first), "stale linked code");
      }
    }
  }
}

// Alternate short and high-pressure blocks on the same allocator. The next
// block must see fresh definition, spill, last-use and rematerialization data.
void check_register_reuse() {
  Cpu cpu;
  auto& jit = *cpu.jit;
  cpu.fail = 1;  // Halt on SVC.
  Address pc = base;
  for (unsigned n : {1u, 96u, 2u, 0u, 31u, 173u, 1u, 32u, 64u, 4u}) {
    std::array<Address, 31> x{};
    std::array<A64::Vector, 32> v{};
    for (unsigned i = 0; i < x.size(); ++i) x[i] = (pc + i) * 0x9e3779b97f4a7c15ull;
    for (unsigned i = 0; i < v.size(); ++i) v[i] = {x[i % 31], ~x[(i + 11) % 31]};
    jit.SetRegisters(x);
    jit.SetVectors(v);
    cpu.words.clear();
    for (unsigned i = 0; i < n; ++i) {
      const auto d = i % 30, a = (i + 13) % 30, b = (i + 19) % 30;
      cpu.words.push_back(0x8b000000 | (b << 16) | (a << 5) | d);  // add xd,xa,xb
      x[d] = x[a] + x[b];
      const auto q = i % 32, s = (i + 9) % 32, t = (i + 21) % 32;
      cpu.words.push_back(0x6e201c00 | (t << 16) | (s << 5) | q);  // eor vq.16b,vs.16b,vt.16b
      v[q] = {v[s][0] ^ v[t][0], v[s][1] ^ v[t][1]};
    }
    cpu.words.push_back(0xd4000001);  // svc #0
    jit.ClearHalt(HaltReason::UserDefined1);
    jit.SetPC(pc);
    require(Has(jit.Run(), HaltReason::UserDefined1), "register pressure halt");
    require(jit.GetRegisters() == x && jit.GetVectors() == v, "stale register state");
    pc += stride;
  }
}

// Alternate long, short and empty fold tables, including addresses
// with the same base but different scales and signed displacements.
void check_address_reuse() {
  Cpu cpu;
  auto& jit = *cpu.jit;
  cpu.fail = 1;  // Halt on SVC. Ordinary accesses must use fastmem.
  Address pc = base;
  unsigned pass = 0;
  for (unsigned count : {3u, 48u, 0u, 2u, 80u, 1u, 4u, 32u, 0u, 7u}) {
    std::array<Address, 128> data{};
    for (unsigned i = 0; i < data.size(); ++i) data[i] = (pc + i) * 0x9e3779b97f4a7c15ull;
    auto expected = data;
    cpu.words.clear();
    for (unsigned i = 0; i < count; ++i) {
      const auto pair = [&](Word load_op, Word store_op, int index) {
        cpu.words.insert(cpu.words.end(), {load_op, 0x91000400, store_op});  // add x0,x0,#1
        ++expected[16 + index];
      };
      switch ((pass + i) % 6) {
      case 0: pair(0xf85f8020, 0xf81f8020, -1); break;  // [x1, #-8]
      case 1: pair(0xf8627820, 0xf8227820, 8); break;   // [x1, x2, lsl #3]
      case 2: pair(0xf8626820, 0xf8226820, 1); break;   // [x1, x2]
      case 3: pair(0xf9400020, 0xf9000020, 0); break;   // [x1]
      case 4: pair(0xc8dffc20, 0xc89ffc20, 0); break;   // ldar / stlr
      case 5: pair(0xf9400020 | (i << 10), 0xf9000020 | (i << 10), i); break;
      }
    }
    cpu.words.push_back(0xd4000001);
    if (pass == 5) jit.ClearCache();
    jit.SetRegister(1, reinterpret_cast<Address>(data.data() + 16));
    jit.SetRegister(2, 8);
    jit.SetPC(pc);
    jit.ClearHalt(HaltReason::UserDefined1);
    require(Has(jit.Run(), HaltReason::UserDefined1), "address reuse halt");
    require(data == expected && !cpu.access, "stale folded address");
    ++pass;
    pc += stride;
  }
}

void trial(Cpu& cpu, bool p) {
  measure(cpu, "return", {add, ret}, 4096, p);
  measure(cpu, "branch", {load, add, 0xf9000420, 0xeb02001f, 0x54ffff81}, 3072, p);
  measure(cpu, "scalar", chain(0x1e202800, 0x1e600800, 8), 1536, p); // FADD S / FMUL D
  measure(cpu, "integer", chain(0x8b000000, 0xca000000, 32), 1024, p); // ADD / EOR
  measure(cpu, "vector", chain(0x4e20d400, 0x6e201c00, 32), 768, p); // FADD / EOR
  measure(cpu, "mixed", chain(0x1e202800, 0x4e20d400, 64), 512, p);
  std::vector<Word> padding(128, nop);
  padding.push_back(ret);
  measure(cpu, "padding", std::move(padding), 512, p);
}
} // namespace

int main() {
  try {
    check_ir_uses();
    check_completion();
    check_aborts(false);
    check_aborts(true);
    check_relink();
    check_register_reuse();
    check_address_reuse();
    Cpu cpu;
    trial(cpu, false);
    trial(cpu, true);
    measure(cpu, "history_return", {add, ret}, 8192, false, true);
    measure(cpu, "history_branch", {load, add, 0xf9000420, 0xeb02001f, 0x54ffff81}, 4096, false, true);
    measure(cpu, "history_vector", chain(0x4e20d400, 0x6e201c00, 32), 768, false, true);
    measure(cpu, "history_profiled", {add, ret}, 4096, true, true);
    for (bool phases : {false, true}) {
      measure(cpu, "memory_gpr", memory_chain(false, false), 512, phases);
      measure(cpu, "memory_gprs", memory_chain(false, true), 512, phases);
      measure(cpu, "memory_vector", memory_chain(true, false), 512, phases);
      measure(cpu, "memory_vectors", memory_chain(true, true), 512, phases);
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "jit_cold: %s\n", e.what());
    return 1;
  }
}
