// SPDX-License-Identifier: GPL-3.0-or-later
// A64 NEON matrix arithmetic on packed floats.
#include <dynarmic/backend/x64/host_feature.h>
#include <dynarmic/common/fp/fpcr.h>
#include <dynarmic/common/fp/fpsr.h>
#include <dynarmic/common/fp/op/FPMulAdd.h>
#include <dynarmic/interface/A64/a64.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace Dynarmic;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using Vector = A64::Vector;
using Feature = Backend::X64::HostFeature;
constexpr u32 dn = 1u << 25, svc = 0xd4000001, sticky = 0x08000002;
constexpr u64 base = 0x10000;

struct Callbacks : A64::UserCallbacks {
  std::vector<u32> words;
  A64::Jit* jit = nullptr;
  std::optional<u32> MemoryReadCode(u64 p) override {
    if (p < base || (p - base) / 4 >= words.size() || p % 4) return {};
    return words[(p - base) / 4];
  }
  u64 MemoryRead(u64, std::size_t) override { throw std::runtime_error("unexpected read"); }
  A64::Vector MemoryRead128(u64) override { throw std::runtime_error("unexpected read128"); }
  void MemoryWrite(u64, u64, std::size_t) override { throw std::runtime_error("unexpected write"); }
  void MemoryWrite128(u64, A64::Vector) override { throw std::runtime_error("unexpected write128"); }
  void InterpreterFallback(u64, std::size_t) { throw std::runtime_error("unexpected fallback"); }
  void ExceptionRaised(u64, A64::Exception) override { throw std::runtime_error("unexpected exception"); }
  void CallSVC(u32) override { jit->HaltExecution(HaltReason::UserDefined1); }
  void AddTicks(u64) override {}
  u64 GetTicksRemaining() override { return 1000; }
  u64 MemoryAtomic(u64, std::size_t, A64::AtomicOp, u64, u64) override { throw std::runtime_error("unexpected atomic"); }
  A64::Vector MemoryAtomicCompareAndSwap128(u64, A64::Vector, A64::Vector) override { throw std::runtime_error("unexpected atomic128"); }
  u64 GetCNTPCT() override { return 0; }
};

A64::UserConfig configure(Callbacks& cb, u32 disabled, bool relaxed, bool cache) {
  A64::UserConfig cfg;
  cfg.callbacks = &cb;
  cfg.enable_cycle_counting = false;
  cfg.disabled_host_features = disabled;
  cfg.enable_register_cache = cache;
  cfg.fastmem_pointer = 0;
  cfg.fastmem_address_space_bits = 64;
  cfg.silently_mirror_fastmem = false;
  cfg.check_halt_on_memory_access = true;
  cfg.enable_bounded_halt_polling = cfg.nzcv_exit_liveness = true;
  cfg.cold_code_region = cfg.compact_block_links = cfg.adjacent_block_links = true;
  cfg.block_alignment = 1;
  if (relaxed) {
    cfg.unsafe_optimizations = true;
    cfg.optimizations |= OptimizationFlag::Unsafe_InaccurateNaN;
  }
  return cfg;
}

using Column = std::array<float, 4>;
constexpr std::array<Column, 4> basis{{
    {1.f, -2.f, 0.5f, 1.5f}, {-0.5f, 1.f, 0.f, 2.f}, {2.f, -1.f, 0.5f, 0.f}, {1.5f, 2.f, 3.f, -2.f}}};

// Indexed lanes give a matrix-vector transform. Packed operations reuse
// the whole vector for each coefficient. Four-column runs interleave the
// four independent accumulators and retain every input until its last use.
std::vector<u32> transform(unsigned columns, bool subtract, bool indexed) {
  std::vector<u32> code;
  if (columns == 1) code.push_back(0x3cc10404);  // LDR Q4,[X0],#16
  else for (u32 j = 0; j < columns; j += 2) code.push_back(0xacc11404 + j + (j << 10));  // LDP Q4,Q5,[X0],#32
  for (u32 i = 0; i < 4; ++i) for (u32 j = 0; j < columns; ++j) {
    const u32 regs = ((4 + j) << 16) | (i << 5) | (8 + j);
    const u32 lane = ((i & 1) << 21) | ((i >> 1) << 11);
    const u32 scalar = i == 0 ? 0x4f809000 : subtract ? 0x4f805000 : 0x4f801000;
    const u32 packed = i == 0 ? 0x6e20dc00 : subtract ? 0x4ea0cc00 : 0x4e20cc00;
    code.push_back((indexed ? scalar | lane : packed) | regs);
  }
  if (columns == 1) code.push_back(0x3c810428);  // STR Q8,[X1],#16
  else for (u32 j = 0; j < columns; j += 2) code.push_back(0xac812428 + j + (j << 10));  // STP Q8,Q9,[X1],#32
  code.push_back(0xf1000442);  // SUBS X2,X2,#1
  code.push_back(0x54000001 | ((-u32(code.size()) & 0x7ffff) << 5));  // B.NE
  code.push_back(svc);
  return code;
}

template<typename T, unsigned lanes>
unsigned check_operations(A64::Jit& jit, Callbacks& cb, bool relaxed) {
  constexpr bool single = sizeof(T) == 4;
  constexpr unsigned count = 16 / sizeof(T);
  using Vec = std::array<T, count>;
  constexpr T sign = T(1) << (sizeof(T) * 8 - 1);
  constexpr T normal = single ? 0x00800000 : 0x0010000000000000;
  constexpr T inf = sign - normal;
  constexpr T one = single ? 0x3f800000 : 0x3ff0000000000000;
  constexpr T snan = inf | 37, qnan = inf | (normal >> 1) | 19;
  constexpr T two = one + normal;
  constexpr std::array<std::array<T, 3>, 20> cases{{
      {one, two, one}, {one, one, one}, {one, one + 1, one - 2},
      {0, 0, one}, {sign, 0, one}, {sign, sign, one}, {0, sign, one | sign},
      {two, inf, 0}, {inf, inf, one}, {one, inf - 1, two},
      {qnan, one, one}, {one, qnan, one}, {one, snan, one},
      {one, snan | sign, qnan}, {qnan, snan, one}, {one, one, snan | sign},
      // FZ and an exact smallest-normal result force the correction path.
      {2 * normal, normal, one}, {2 * normal, normal | sign, one},
      {sign | (2 * normal), normal, one}, {sign | (2 * normal), normal | sign, one}}};
  unsigned checks = 0;
  constexpr u32 shape = (lanes == count ? 1u << 30 : 0) | (single ? 0 : 1u << 22);
  constexpr std::array<std::array<u32, 2>, 5> sources{{{1, 2}, {0, 2}, {1, 0}, {1, 1}, {0, 0}}};
  for (bool subtract : {false, true}) for (const auto& [n, m] : sources) {
    // count denotes a vector operand. Smaller indices select one lane.
    for (u32 index = 0; index <= count; ++index) {
      const bool indexed = index != count;
      const u32 lane_bits = single ? ((index & 1) << 21) | ((index >> 1) << 11) : index << 11;
      const u32 indexed_op = (subtract ? 0x0f805000 : 0x0f801000) | lane_bits;
      const u32 packed_op = subtract ? 0x0ea0cc00 : 0x0e20cc00;
      const u32 word = shape | (indexed ? indexed_op : packed_op) | (m << 16) | (n << 5);
      const auto pc = base + 4 * cb.words.size();
      cb.words.insert(cb.words.end(), {word, svc});
      for (u32 mode = 0; mode < 16; ++mode) for (const auto& values : cases) {
        const u32 fpcr = mode << 22;
        std::array<Vec, 3> regs{};
        for (u32 r = 0; r < 3; ++r) {
          regs[r].fill(snan);
          for (unsigned i = 0; i < lanes; ++i) regs[r][i] = values[r];
        }
        if (indexed && m == 2) {
          regs[m].fill(snan);
          regs[m][index] = values[m];
        }
        FP::FPSR status{sticky};
        Vec expected{};
        for (unsigned i = 0; i < lanes; ++i) {
          const T a = regs[0][i], b = regs[n][i], c = regs[m][indexed ? index : i];
          expected[i] = subtract ? FP::FPMulSub<T>(a, b, c, FP::FPCR{fpcr}, status)
                                 : FP::FPMulAdd<T>(a, b, c, FP::FPCR{fpcr}, status);
        }
        jit.ClearHalt(HaltReason::UserDefined1);
        for (u32 r = 0; r < 3; ++r) jit.SetVector(r, std::bit_cast<Vector>(regs[r]));
        jit.SetPstate(0xb0000000);
        jit.SetFpcr(fpcr);
        jit.SetFpsr(sticky);
        jit.SetPC(pc);
        if (!Has(jit.Run(), HaltReason::UserDefined1)) throw std::runtime_error("missing FMA halt");
        auto result = std::bit_cast<Vec>(jit.GetVector(0));
        if (relaxed && !(fpcr & dn)) {
          for (unsigned i = 0; i < lanes; ++i) {
            if ((expected[i] & ~sign) > inf && (result[i] & ~sign) >= (inf | (normal >> 1)))
              result[i] = expected[i];
          }
        }
        if (result != expected || jit.GetFpsr() != status.Value() || jit.GetPstate() != 0xb0000000 ||
            jit.GetVector(1) != std::bit_cast<Vector>(regs[1]) || jit.GetVector(2) != std::bit_cast<Vector>(regs[2])) {
          std::fprintf(stderr, "op=%08x fpcr=%x input=%td lane0=%llx expected=%llx fpsr=%x want=%x\n",
                       word, fpcr, &values - cases.data(), static_cast<unsigned long long>(result[0]),
                       static_cast<unsigned long long>(expected[0]), jit.GetFpsr(), status.Value());
          throw std::runtime_error("fused vector multiply-add/subtract");
        }
        ++checks;
      }
    }
  }
  return checks;
}

void check(u32 disabled, bool relaxed, bool cache) {
  Callbacks cb;
  A64::Jit jit(configure(cb, disabled, relaxed, cache));
  cb.jit = &jit;
  // A separately visible negation must retain its sign after FMLA uses it.
  cb.words = {0x6ea0f823, 0x4e22cc60, 0x4ea31c64, svc};  // FNEG V3,V1 / FMLA V0,V3,V2 / MOV V4,V3
  jit.SetVector(0, {0, 0});
  jit.SetVector(1, {0x3f8000003f800000, 0x3f8000003f800000});
  jit.SetVector(2, {0x4000000040000000, 0x4000000040000000});
  jit.SetPC(base);
  const Vector neg{0xbf800000bf800000, 0xbf800000bf800000};
  if (!Has(jit.Run(), HaltReason::UserDefined1) || jit.GetVector(3) != neg || jit.GetVector(4) != neg ||
      jit.GetVector(0) != Vector{0xc0000000c0000000, 0xc0000000c0000000}) throw std::runtime_error("live FNEG");
  unsigned checks = check_operations<u32, 2>(jit, cb, relaxed);
  checks += check_operations<u32, 4>(jit, cb, relaxed);
  checks += check_operations<u64, 2>(jit, cb, relaxed);
  std::printf("jit_matrix %u cases passed disabled=%x relaxed=%d cache=%d\n", checks, disabled, relaxed, cache);
}

void benchmark(u32 disabled, const char* prefix) {
  Callbacks cb;
  A64::Jit jit(configure(cb, disabled, true, true));
  cb.jit = &jit;
  constexpr unsigned count = 65536;
  std::vector<Column> input(count), expected(count), output(count);
  std::mt19937_64 rng(42);
  for (auto& item : input) for (auto& lane : item) lane = float(int(rng() % 1024) - 512) * 0.25f;
  for (u32 mode = 0; mode < 4; ++mode) for (bool indexed : {true, false})
    for (bool subtract : {false, true}) for (u32 columns : {1u, 4u}) {
      const u32 fpcr = mode << 24;
      for (unsigned j = 0; j < count; ++j) for (unsigned i = 0; i < 4; ++i) {
        float value = basis[0][i] * input[j][indexed ? 0 : i];
        for (unsigned k = 1; k < 4; ++k) {
          value = std::fma(subtract ? -basis[k][i] : basis[k][i], input[j][indexed ? k : i], value);
        }
        expected[j][i] = value;
      }
      const std::string name = std::string(prefix) + (indexed ? "indexed" : "packed") +
          (subtract ? "_sub" : "_add") + std::to_string(columns) +
          (mode & 1 ? "_fz" : "") + (mode & 2 ? "_dn" : "");
      std::array<double, 24> ns{};
      const auto code = transform(columns, subtract, indexed);
      for (auto& t : ns) {
        const auto pc = base + 4 * cb.words.size();
        cb.words.insert(cb.words.end(), code.begin(), code.end());
        const auto run = [&](unsigned n) {
          jit.ClearHalt(HaltReason::UserDefined1);
          jit.SetRegister(0, reinterpret_cast<std::uintptr_t>(input.data()));
          jit.SetRegister(1, reinterpret_cast<std::uintptr_t>(output.data()));
          jit.SetRegister(2, n / columns);
          for (unsigned i = 0; i < 4; ++i) jit.SetVector(i, std::bit_cast<Vector>(basis[i]));
          jit.SetFpcr(fpcr);
          jit.SetFpsr(0);
          jit.SetPC(pc);
          jit.Run();
        };
        run(256);
        const auto start = std::chrono::steady_clock::now();
        run(count);
        t = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / count;
        if (jit.GetRegister(2) || output != expected || jit.GetFpsr()) throw std::runtime_error("matrix output " + name);
      }
      std::sort(ns.begin(), ns.end());
      std::printf("matrix case=%s iterations=%u layouts=%zu ns=%.3f\n", name.c_str(), count, ns.size(), (ns[11] + ns[12]) / 2);
    }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc == 2 && std::string(argv[1]) == "benchmark") {
      benchmark(0, "");
      benchmark(u32(Feature::AVX512F), "no512_");
      return 0;
    }
    for (u32 disabled : {0u, u32(Feature::AVX512F), u32(Feature::FMA), ~u32(0)})
      for (bool relaxed : {false, true}) for (bool cache : {false, true}) check(disabled, relaxed, cache);
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
  }
}
