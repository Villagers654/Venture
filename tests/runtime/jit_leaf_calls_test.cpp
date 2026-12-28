// SPDX-License-Identifier: GPL-3.0-or-later
// A64 BL to tiny getters. Compare real guest calls with folded leaves,
// including fault state, code changes, stepping and portable installations.
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace Dynarmic;
using Word = std::uint32_t;
using Address = std::uint64_t;
constexpr Address base = 0x400000;
constexpr unsigned target = 64;
constexpr Address leaf = base + target * 4;
constexpr Word ret = 0xd65f03c0, svc = 0xd4000001, bti = 0xd503245f;
constexpr Word getter = 0xf9400020; // LDR X0, [X1]
constexpr Word add = 0x91000400;    // ADD X0, X0, #1

void require(bool ok, const char* what) {
  if (!ok) throw std::runtime_error(what);
}

struct Cpu final : A64::UserCallbacks {
  std::array<Word, 96> code{};
  ExclusiveMonitor monitor{1};
  unsigned copies = 1, reads = 0;
  unsigned continuations = 0;
  Address pair_data = 0, stored = 0;
  unsigned captures = 0;
  unsigned installs = 0;
  std::vector<std::uint8_t> bytes;
  std::unique_ptr<A64::Jit> jit;

  explicit Cpu(std::initializer_list<Word> body) {
    code[0] = 0x94000000 | target; // BL leaf
    code[1] = svc;
    std::copy(body.begin(), body.end(), code.begin() + target);
  }

  void start(bool fold, bool portable = false, bool bounded = true, bool inline_pop = false) {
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
    c.cold_code_region = true;
    c.compact_block_links = true;
    c.adjacent_block_links = true;
    c.block_alignment = 1;
    c.enable_bounded_halt_polling = bounded;
    c.fast_dispatch_table_bits = 16;
    c.fast_dispatch_table_pages = true;
    c.dispatch_site_cache = true;
    c.nzcv_exit_liveness = true;
    c.inline_rsb_pop = inline_pop;
    c.inline_outlined_atomics = true;
    c.inline_leaf_calls = fold;
    c.code_cache_size = 32 << 20;
    if (portable) {
      c.portable_block_sink = [this](Address pc, const std::uint8_t* data, std::size_t size) {
        if (pc != base) return;
        ++captures;
        if (bytes.empty()) bytes.assign(data, data + size);
      };
      c.portable_block_source = [this](Address pc) -> std::pair<const std::uint8_t*, std::size_t> {
        if (pc != base || bytes.empty()) return {};
        ++installs;
        return {bytes.data(), bytes.size()};
      };
    }
    jit = std::make_unique<A64::Jit>(c);
  }

  std::optional<Word> MemoryReadCode(Address pc) override {
    if (pc < base || pc - base >= copies * sizeof(code)) return std::nullopt;
    const auto offset = (pc - base) % sizeof(code);
    ++reads;
    if (offset == 4) ++continuations;
    return code[offset / 4];
  }
  Address MemoryRead(Address p, std::size_t size) override {
    // After a fault the JIT can keep this access on its callback path
    // across invalidation. Service the same two words as direct memory.
    if (pair_data && size <= sizeof(Address) && p - pair_data <= 2 * sizeof(Address) - size) {
      Address result = 0;
      std::memcpy(&result, reinterpret_cast<const void*>(p), size);
      return result;
    }
    if (p == 0x78) return 42; // successful first half of a faulting LDP
    require(p == 0x80, "unexpected memory read");
    jit->HaltExecution(HaltReason::MemoryAbort);
    return 0;
  }
  void MemoryWrite(Address p, Address value, std::size_t size) override {
    if (p == 0x78 && size == sizeof(Address)) {
      stored = value;
      return;
    }
    require(p == 0x80, "unexpected memory write");
    jit->HaltExecution(HaltReason::MemoryAbort);
  }
  A64::Vector MemoryRead128(Address) override { throw std::runtime_error("unexpected vector read"); }
  void MemoryWrite128(Address, A64::Vector) override { throw std::runtime_error("unexpected vector write"); }
  Address MemoryAtomic(Address, std::size_t, A64::AtomicOp, Address, Address) override {
    throw std::runtime_error("unexpected atomic");
  }
  A64::Vector MemoryAtomicCompareAndSwap128(Address, A64::Vector, A64::Vector) override {
    throw std::runtime_error("unexpected CASP");
  }
  void CallSVC(Word) override { jit->HaltExecution(HaltReason::UserDefined1); }
  void ExceptionRaised(Address, A64::Exception) override { throw std::runtime_error("unexpected exception"); }
  void AddTicks(Address) override {}
  Address GetTicksRemaining() override { return 1000000; }
  Address GetCNTPCT() override { return 0; }

  void reset(Address arg, unsigned count = 1) {
    jit->ClearHalt(HaltReason::UserDefined1);
    jit->ClearHalt(HaltReason::MemoryAbort);
    jit->SetPC(base);
    jit->SetPstate(0x60000000);
    jit->SetRegister(0, 17);
    jit->SetRegister(1, arg);
    jit->SetRegister(3, count);
    jit->SetRegister(4, 0);
    jit->SetRegister(30, 0);
  }

  Address run(Address arg = 0) {
    reset(arg);
    require(Has(jit->Run(), HaltReason::UserDefined1), "missing stop");
    require(jit->GetPC() == base + 8 && jit->GetRegister(30) == base + 4, "wrong return location");
    require(jit->GetPstate() == 0x60000000, "flags changed");
    return jit->GetRegister(0);
  }
};

void behavior() {
  const auto recognized = [](std::initializer_list<Word> body, bool fold = true, bool bounded = true) {
    Cpu cpu(body);
    cpu.start(fold, false, bounded);
    require(cpu.jit->Precompile(base), "could not translate caller");
    return cpu.continuations != 0; // The caller reaches the SVC only after inlining.
  };
  require(recognized({getter, ret}), "missed load");
  require(recognized({bti, getter, 0xb9400800, 0x53041000, ret}), "missed three-instruction getter");
  require(!recognized({getter, ret}, false), "opt-out");
  require(!recognized({getter, ret}, true, false), "precise polling");
  require(!recognized({getter, 0xd65f0020}), "return through X1");
  require(!recognized({0xf940003e, ret}), "load into LR");
  require(!recognized({0x9100041e, ret}), "arithmetic into LR");
  require(!recognized({0x54000040, ret}), "conditional branch");
  require(!recognized({0xf8408420, ret}), "writeback");
  require(!recognized({0x53400000, ret}), "reserved UBFM");
  require(!recognized({0x52c00000, ret}), "reserved MOVZ");
  require(!recognized({0x12007c00, ret}), "reserved logical mask");
  require(recognized({0x3dc0003e, ret}), "missed vector getter");
  require(recognized({0xf9000020, ret}), "missed setter");
  require(recognized({0xa9400820, 0x8b020000, ret}), "missed LDP and ADD");
  require(recognized({0x6d400420, 0x1e612800, 0x9e660000, ret}), "missed FP pair");
  require(recognized({0xad407c3e, 0x4e3fd7c0, ret}), "missed NEON pair");
  require(recognized({0xb9400020, 0x4a404000, 0x1b007c00, ret}), "missed logical and multiply");
  require(!recognized({0xa940083e, ret}) && !recognized({0xa9407820, ret}), "LDP writes LR");
  require(!recognized({0xa8c10820, ret}) && !recognized({0xa9bf0820, ret}), "pair writeback");
  require(!recognized({0xa9400020, ret}) && !recognized({0xad400020, ret}), "duplicate load destinations");
  require(!recognized({0x69000820, ret}) && !recognized({0xed400420, ret}), "reserved pair");
  require(!recognized({0x9e66001e, ret}), "FMOV writes LR");
  require(!recognized({0x1ea12800, ret}) && !recognized({0x0e7fd7c0, ret}), "reserved FP size");
  require(!recognized({0x0bc10020, ret}) && !recognized({0x0b018020, ret}), "invalid ADD shift");
  require(!recognized({0x4a408000, ret}) && !recognized({0x6a010020, ret}), "invalid or flag-setting shift");
  require(!recognized({0x9b02083e, ret}), "multiply writes LR");
  require(!recognized({add, add, add, add, ret}), "too long");

  for (bool fold : {false, true}) {
    Cpu address({0x10000000, ret}); // ADR X0, .
    address.start(fold);
    require(address.run() == leaf, "PC-relative addressing");
    Cpu link({0xaa1e03e0, ret}); // MOV X0, LR
    link.start(fold);
    require(link.run() == base + 4, "observed LR");

    std::array<Address, 2> object{0x12345678fedcba99ull, 0x8000000000000000ull};
    const auto ptr = reinterpret_cast<Address>(object.data());
    Cpu bit({0x39400020, 0x12000000, ret}); // LDRB W0, [X1] / AND W0, W0, #1
    bit.start(fold);
    require(bit.run(ptr) == 1, "bit mask");
    Cpu sign({0xb9800020, ret}); // LDRSW X0, [X1]
    sign.start(fold);
    require(sign.run(ptr) == 0xfffffffffedcba99ull, "sign extension");
    Cpu quad({0x3dc0003e, ret}); // LDR Q30, [X1]
    quad.start(fold);
    quad.run(ptr);
    require(quad.jit->GetVector(30) == object, "vector leaf");
    Cpu scalar({0xbd400020, ret}); // LDR S0, [X1]
    scalar.start(fold);
    scalar.jit->SetVector(0, {~0ull, ~0ull});
    scalar.run(ptr);
    require(scalar.jit->GetVector(0) == A64::Vector{0xfedcba99, 0}, "scalar leaf");
    Cpu store({0xf9000020, ret}); // STR X0, [X1]
    store.start(fold);
    require(store.run(ptr) == 17 && object[0] == 17 && object[1] == 0x8000000000000000ull, "store leaf");
    store.reset(0x80);
    require(Has(store.jit->Run(), HaltReason::MemoryAbort), "missing store abort");
    require(store.jit->GetPC() == leaf && store.jit->GetRegister(30) == base + 4, "store abort PC or LR");

    Cpu fault({bti, add, getter, ret});
    fault.start(fold);
    fault.reset(0x80);
    require(Has(fault.jit->Run(), HaltReason::MemoryAbort), "missing abort");
    require(fault.jit->GetPC() == leaf + 8, "fault PC");
    require(fault.jit->GetRegister(30) == base + 4, "fault LR");
    require(fault.jit->GetRegister(0) == 18 && fault.jit->GetRegister(1) == 0x80, "fault GPRs");
    require(fault.jit->GetPstate() == 0x60000000, "fault flags");
  }

  Cpu step({add, ret});
  step.start(true);
  step.reset(0);
  step.jit->Step();
  require(step.jit->GetPC() == leaf && step.jit->GetRegister(30) == base + 4, "step skipped BL");
  require(step.jit->GetRegister(0) == 17, "step ran the callee");

  Cpu rewrite({0xd503201f, add, ret, ret});
  rewrite.start(true, true);
  require(rewrite.run() == 18 && rewrite.captures == 1, "capture folded block");
  rewrite.start(true, true);
  require(rewrite.run() == 18 && rewrite.installs == 1 && rewrite.captures == 1, "reinstall folded block");
  rewrite.code[target + 2] = add; // Rewrite the original RET in the installed block.
  rewrite.jit->InvalidateCacheRange(leaf + 8, 4);
  require(rewrite.run() == 19, "rewriting RET must invalidate its caller");
  require(rewrite.captures == 2, "stale record rejected after invalidation");
  rewrite.code[target] = add; // Recheck even a skipped leading NOP on a fresh installation.
  rewrite.start(true, true);
  require(rewrite.run() == 20 && rewrite.captures == 3, "stale prefix rejected");
}

void pairs() {
  for (bool fold : {false, true}) {
    alignas(16) std::array<Address, 8> object{0x12345678fedcba99ull, 0x201, 123, ~0ull};
    const auto ptr = reinterpret_cast<Address>(object.data());
    Cpu sign({0x69400820, ret}); // LDPSW X0, X2, [X1]
    sign.start(fold);
    require(sign.run(ptr) == 0xfffffffffedcba99ull && sign.jit->GetRegister(2) == 0x12345678, "sign pair");
    Cpu copy({0xad407c3e, 0xad017c3e, ret}); // LDP Q30, Q31 / STP Q30, Q31
    copy.start(fold);
    copy.run(ptr);
    require(std::equal(object.begin(), object.begin() + 4, object.begin() + 4), "vector pair copy");

    Cpu store({bti, add, 0xa9000820, ret}); // STP X0, X2, [X1]
    store.start(fold);
    for (Address fault : {0x80u, 0x78u}) {
      store.reset(fault);
      store.stored = 0;
      require(Has(store.jit->Run(), HaltReason::MemoryAbort), "pair store did not fault");
      require(store.jit->GetPC() == leaf + 8 && store.jit->GetRegister(30) == base + 4, "pair store abort PC or LR");
      require(store.stored == (fault == 0x78 ? 18 : 0), "wrong writes before STP abort");
    }

    Cpu load({bti, add, 0xa9400820, ret}); // LDP X0, X2, [X1]
    load.pair_data = ptr;
    load.start(fold, true);
    require(load.run(ptr) == object[0] && load.jit->GetRegister(2) == object[1], "load pair");
    load.start(fold, true);
    require(load.jit->Precompile(base) && load.installs == 1 && load.captures == 1, "pair not reinstalled");
    for (Address fault : {0x80u, 0x78u}) {
      load.reset(fault);
      load.jit->SetRegister(2, 19);
      require(Has(load.jit->Run(), HaltReason::MemoryAbort), "pair access did not fault");
      require(load.jit->GetPC() == leaf + 8 && load.jit->GetRegister(30) == base + 4, "pair abort PC or LR");
      require(load.jit->GetRegister(0) == 18 && load.jit->GetRegister(2) == 19, "partial LDP results");
    }
    load.code[target + 2] = 0x29400820; // LDP W0, W2, [X1]
    load.jit->InvalidateCacheRange(leaf + 8, 4);
    require(load.run(ptr) == 0xfedcba99 && load.jit->GetRegister(2) == 0x12345678, "stale pair");
  }
}

// Include NaNs, denormals, infinities and signed zero, plus active rounding,
// default-NaN and flush-to-zero modes. Check the entire register file and
// accumulated FP status against normal BL/RET execution.
void math(std::initializer_list<Word> body) {
  Cpu normal(body), folded(body);
  normal.start(false);
  folded.start(true);
  require(folded.jit->Precompile(base) && folded.continuations, "arithmetic leaf was not folded");
  constexpr Address bits[]{0, 0x8000000080000000, 1, 0x3ff000003f800000, 0xbfe00000bf000000,
                           0x7ff000007f800000, 0x7ff800017fc00001, 0x7ff000017f800001, ~0ull};
  for (Word fpcr : {0u, 1u << 22, 2u << 22, 3u << 22, 3u << 24}) {
    for (unsigned i = 0; i < std::size(bits); ++i) {
      const auto value = [&](unsigned index) { return bits[(i + index) % std::size(bits)]; };
      for (auto* cpu : {&normal, &folded}) {
        cpu->jit->SetFpcr(fpcr);
        cpu->jit->SetFpsr(0);
        cpu->jit->SetRegister(2, value(2));
        for (unsigned r : {0u, 1u, 2u, 3u, 30u, 31u})
          cpu->jit->SetVector(r, {value(r), value(r + 2)});
        cpu->run(value(0));
      }
      require(normal.jit->GetVectors() == folded.jit->GetVectors(), "vector results");
      require(normal.jit->GetRegisters() == folded.jit->GetRegisters(), "integer results");
      require(normal.jit->GetFpcr() == folded.jit->GetFpcr() && normal.jit->GetFpsr() == folded.jit->GetFpsr(), "FP status");
    }
  }
}

// Give every caller and leaf distinct guest PCs. Include translation of
// both the callee and the return site whenever the call stays out of line.
void translate(bool fold, const char* name, std::initializer_list<Word> body) {
  Cpu cpu(body);
  cpu.start(fold);
  constexpr unsigned n = 1024;
  cpu.copies = n;
  const auto begin = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < n; ++i) {
    const Address pc = base + i * sizeof(cpu.code);
    require(cpu.jit->Precompile(pc), "precompile BL");
    if (cpu.continuations == i) { // caller stopped at BL
      require(cpu.jit->Precompile(pc + target * 4), "precompile leaf");
      require(cpu.jit->Precompile(pc + 4), "precompile return");
    }
  }
  const auto time = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - begin).count();
  require(cpu.continuations == n, "missing or repeated continuation");
  std::printf("leaf case=compile_%s folded=%u iterations=%u ns=%.3f words=%u\n",
              name, unsigned(fold), n, time / n, cpu.reads);
}

void benchmark(const char* name, std::initializer_list<Word> body, Address input, Address expected, bool fold, bool inline_pop = false) {
  Cpu cpu(body);
  cpu.code[1] = 0x8b000084; // ADD X4, X4, X0
  cpu.code[2] = 0xf1000463; // SUBS X3, X3, #1
  cpu.code[3] = 0x54ffffa1; // B.NE to BL
  cpu.code[4] = svc;
  cpu.start(fold, false, true, inline_pop);
  cpu.reset(input, 256);
  require(Has(cpu.jit->Run(), HaltReason::UserDefined1), "warmup");
  constexpr unsigned n = 1000000;
  cpu.reset(input, n);
  const auto begin = std::chrono::steady_clock::now();
  const auto stop = cpu.jit->Run();
  const auto time = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - begin).count();
  require(Has(stop, HaltReason::UserDefined1) && cpu.jit->GetPC() == base + 20, "loop exit");
  require(cpu.jit->GetRegister(4) == expected * n && cpu.jit->GetRegister(3) == 0, "loop result");
  require(cpu.jit->GetRegister(0) == expected, "last result");
  require(cpu.jit->GetRegister(30) == base + 4, "loop LR");
  std::printf("leaf case=%s folded=%u iterations=%u ns=%.3f\n", name, unsigned(fold), n, time / n);
}
} // namespace

int main(int argc, char** argv) {
  try {
    behavior();
    pairs();
    math({0x9e670020, 0x1e614000, 0x1e61c000, ret}); // FMOV, FNEG, FSQRT
    math({0x1e20c020, 0x1e211800, 0x1e260000, ret}); // FABS, FDIV, FMOV
    math({0x1f010800, ret});                         // FMADD S
    math({0x1f420c20, ret});                         // FMADD D
    math({0x4e3fcfc0, ret});                         // FMLA
    math({0x4ebfd7c0, ret});                         // FSUB
    math({0x6e7fdfc0, ret});                         // FMUL
    math({0x0b010820, 0x4b000020, ret});             // ADD, SUB
    math({0x9b020820, ret});                         // MADD
    const std::array<Address, 2> object{37, 0x50};
    const auto ptr = reinterpret_cast<Address>(object.data());
    const std::array<double, 2> factors{1.5, 2.0};
    const std::array<float, 8> lanes{1, 2, 3, 4, 5, 6, 7, 8};
    const bool reverse = argc > 1 && std::string_view(argv[1]) == "--reverse";
    for (bool fold : {reverse, !reverse}) {
      benchmark("field", {getter, ret}, ptr, 37, fold);
      benchmark("flag", {bti, getter, 0xb9400800, 0x53041000, ret}, reinterpret_cast<Address>(&ptr), 1, fold);
      benchmark("address", {0x91004020, ret}, 5, 21, fold); // ADD X0, X1, #16
      benchmark("sum_pair", {0xa9400820, 0x8b020000, ret}, ptr, 117, fold);
      benchmark("mix", {0xb9400020, 0x4a404000, 0x1b007c00, ret}, ptr, 1369, fold);
      benchmark("double_product", {0x6d400420, 0x1e610800, 0x9e660000, ret},
                reinterpret_cast<Address>(factors.data()), 0x4008000000000000ull, fold);
      benchmark("sum_4s", {0xad407c3e, 0x4e3fd7c0, 0x9e660000, ret},
                reinterpret_cast<Address>(lanes.data()), 0x4100000040c00000ull, fold);
      benchmark("field_local_pop", {getter, ret}, ptr, 37, fold, true);
      benchmark("flag_local_pop", {bti, getter, 0xb9400800, 0x53041000, ret}, reinterpret_cast<Address>(&ptr), 1, fold, true);
      benchmark("ordinary_local_pop", {getter, add, add, add, ret}, ptr, 40, fold, true);
      translate(fold, "field", {getter, ret});
      translate(fold, "sum_pair", {0xa9400820, 0x8b020000, ret});
      translate(fold, "double_product", {0x6d400420, 0x1e610800, 0x9e660000, ret});
      translate(fold, "ordinary", {getter, add, add, add, ret});
      benchmark("ordinary", {getter, add, add, add, ret}, ptr, 40, fold);
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "jit_leaf_calls failed: %s\n", e.what());
    return 1;
  }
}
