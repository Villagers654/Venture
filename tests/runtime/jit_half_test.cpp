// SPDX-License-Identifier: GPL-3.0-or-later
// A64 NEON packed half/single conversions, including FPCR and sticky FPSR.
#include <dynarmic/backend/x64/host_feature.h>
#include <dynarmic/common/fp/fpcr.h>
#include <dynarmic/common/fp/fpsr.h>
#include <dynarmic/common/fp/op/FPConvert.h>
#include <dynarmic/interface/A64/a64.h>
#include <tests/A32/testenv.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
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
constexpr u32 svc = 0xd4000001, sticky = 0x08000002;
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

A64::UserConfig configure(Callbacks& cb, u32 disabled, bool cache) {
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
  return cfg;
}

using Half = std::array<std::uint16_t, 8>;
using Single = std::array<u32, 4>;
constexpr u32 fcvtl = 0x0e217800, fcvtn = 0x0e216800, upper = 1u << 30;

Vector convert(Vector dst, Vector src, bool widen, bool high, FP::FPCR fpcr, FP::FPSR& fpsr) {
  const unsigned start = high ? 4 : 0;
  if (widen) {
    const Half input = std::bit_cast<Half>(src);
    Single result{};
    for (unsigned i = 0; i < 4; ++i) {
      result[i] = FP::FPConvert<u32>(input[start + i], fpcr, fpcr.RMode(), fpsr);
    }
    return std::bit_cast<Vector>(result);
  }
  const Single input = std::bit_cast<Single>(src);
  Half result = high ? std::bit_cast<Half>(dst) : Half{};
  for (unsigned i = 0; i < 4; ++i) {
    result[start + i] = FP::FPConvert<std::uint16_t>(input[i], fpcr, fpcr.RMode(), fpsr);
  }
  return std::bit_cast<Vector>(result);
}

void check(u32 disabled, bool cache) {
  Callbacks cb;
  A64::Jit jit(configure(cb, disabled, cache));
  cb.jit = &jit;
  constexpr Vector canary{0x43128765aaee0931, 0x29877f0116980342};
  // Single inputs around signed zero, subnormal flushing, tie, min-normal
  // and overflow thresholds. Replicate each first so other lanes cannot
  // hide a missing or spurious exception, then exercise mixed lanes.
  constexpr std::array<u32, 27> values{
      0, 1, 0x7fffff, 0x800000, 0x32ffffff, 0x33000000, 0x33000001,
      0x33800000, 0x387fc000, 0x387fdfff, 0x387fe000, 0x387fe001, 0x387fffff, 0x38800000,
      0x3f800000, 0x3f801000, 0x3f801001, 0x3f803000, 0x477fe000, 0x477ff000,
      0x47800000, 0x47ffe000, 0x7f7fffff, 0x7f800000, 0x7f800001, 0x7fa00123, 0x7fc5abcd};
  std::mt19937_64 rng(42);
  unsigned checks = 0;
  for (bool widen : {false, true}) for (bool high : {false, true}) for (bool alias : {false, true}) {
    const u32 word = (widen ? fcvtl : fcvtn) | (high ? upper : 0) | (alias ? 0 : 1u << 5);
    const auto pc = base + 4 * cb.words.size();
    cb.words.insert(cb.words.end(), {word, svc});
    for (u32 mode = 0; mode < 64; ++mode) {
      const u32 fpcr = ((mode & 31) << 22) | ((mode >> 5) << 19);
      const auto run = [&](Vector src) {
        const Vector dst = alias ? src : canary;
        FP::FPSR fpsr{sticky};
        const auto expected = convert(dst, src, widen, high, FP::FPCR{fpcr}, fpsr);
        jit.ClearHalt(HaltReason::UserDefined1);
        jit.SetVector(0, dst);
        jit.SetVector(1, src);
        jit.SetFpcr(fpcr);
        jit.SetFpsr(sticky);
        jit.SetPstate(0xb0000000);
        jit.SetPC(pc);
        if (!Has(jit.Run(), HaltReason::UserDefined1)) throw std::runtime_error("missing FCVT halt");
        if (jit.GetFpsr() != fpsr.Value() || jit.GetPstate() != 0xb0000000 ||
            jit.GetVector(0) != expected || jit.GetVector(1) != src) {
          const unsigned i = high && !widen;
          std::fprintf(stderr, "word=%08x fpcr=%x input=%llx output=%llx want=%llx fpsr=%x want=%x\n",
                       word, fpcr, static_cast<unsigned long long>(src[high && widen]),
                       static_cast<unsigned long long>(jit.GetVector(0)[i]),
                       static_cast<unsigned long long>(expected[i]), jit.GetFpsr(), fpsr.Value());
          throw std::runtime_error("half conversion");
        }
        ++checks;
      };
      if (widen) {
        // Exhaust all half encodings with each of IEEE, default NaN and
        // alternative half formats. Keep signaling NaNs in unused lanes.
        if (mode % 8 == 0) for (u32 first = 0; first < 65536; first += 4) {
          Half src{};
          src.fill(0x7c01);
          for (u32 i = 0; i < 4; ++i) src[(high ? 4 : 0) + i] = std::uint16_t(first + i);
          run(std::bit_cast<Vector>(src));
        }
      } else {
        for (u32 value : values) for (u32 sign : {0u, 1u << 31}) {
          Single src;
          src.fill(value | sign);
          run(std::bit_cast<Vector>(src));
        }
      }
      for (unsigned trial = 0; trial < 128; ++trial) run({rng(), rng()});
    }
  }
  std::printf("jit_half %u cases passed disabled=%x cache=%d\n", checks, disabled, cache);
}

// A32 VCVT uses standard FPSCR regardless of the scalar rounding and flush
// settings. Compare both scalar modes after a real NaN has read the constant.
void benchmark_a32(u32 disabled, const char* prefix) {
  for (bool widen : {false, true}) for (u32 mode : {0u, 0x03000000u}) {
    ArmTestEnv env;
    A32::UserConfig config;
    config.callbacks = &env;
    config.disabled_host_features = disabled;
    A32::Jit jit(config);
    constexpr unsigned count = 16384;
    std::array<double, 24> ns{};
    for (auto& t : ns) {
      const auto pc = u32(env.code_mem.size() * 4);
      env.code_mem.insert(env.code_mem.end(), {
          widen ? 0xf3b64700u : 0xf3b60602u,  // VCVT.F32.F16 Q2,D0 or VCVT.F16.F32 D0,Q1
          0xe2500001, 0x1afffffc, 0xeafffffe});  // SUBS R0,R0,#1 / BNE -16 / B .
      const auto run = [&](unsigned n, bool nan) {
        jit.Regs()[0] = n;
        jit.Regs()[15] = pc;
        jit.SetFpscr(mode);
        jit.SetCpsr(0x1d0);
        const u32 half = nan ? 0x7e007e00 : 0x3c003c00;
        const u32 full = nan ? 0x7fc00000 : 0x3f800000;
        jit.ExtRegs().fill(widen ? half : full);
        env.ticks_left = 3 * n;
        const auto start = std::chrono::steady_clock::now();
        jit.Run();
        const auto duration = std::chrono::steady_clock::now() - start;
        if (jit.Regs()[0] || jit.Fpscr() != mode) throw std::runtime_error("A32 conversion flags");
        for (u32 i = 0; i < (widen ? 4u : 2u); ++i)
          if (jit.ExtRegs()[(widen ? 8 : 0) + i] != (widen ? full : half)) throw std::runtime_error("A32 conversion output");
        return std::chrono::duration<double, std::nano>(duration).count() / n;
      };
      run(1, true);
      run(256, false);
      t = run(count, false);
    }
    std::sort(ns.begin(), ns.end());
    std::printf("half case=%sa32_%s%s iterations=%u layouts=%zu ns=%.3f\n", prefix, widen ? "widen" : "narrow",
                mode ? "_standard" : "", count, ns.size(), (ns[11] + ns[12]) / 2);
  }
}

// Transcode the whole buffer, either one instruction at a time or paired
// FCVTL / FCVTL2 and FCVTN / FCVTN2 to use all eight half lanes.
void benchmark(u32 disabled, const char* prefix, bool prime = false) {
  Callbacks cb;
  A64::Jit jit(configure(cb, disabled, true));
  cb.jit = &jit;
  if (prime) {
    // A finite-only run can leave every default-NaN load masked off.
    // Also measure the same loops after an active load from the pool.
    cb.words = {fcvtn | (1u << 5), svc};
    jit.SetVector(1, {0x7fc00000, 0});
    jit.SetFpcr(1u << 25);
    jit.SetFpsr(0);
    jit.SetPC(base);
    if (!Has(jit.Run(), HaltReason::UserDefined1) || jit.GetVector(0) != Vector{0x7e00, 0} ||
        jit.GetFpsr()) throw std::runtime_error("NaN constant");
  }
  const unsigned count = disabled == u32(Feature::F16C) ? 4096 : 16384;
  std::mt19937_64 rng(42);
  for (bool widen : {true, false}) for (u32 shape = 0; shape < 3; ++shape) {
    const bool high = shape == 1, pair = shape == 2;
    const unsigned n = pair ? count / 2 : count;
    std::vector<Vector> input(n * (pair && !widen ? 2 : 1));
    std::vector<Vector> expected(n * (pair && widen ? 2 : 1)), output(expected.size());
    for (auto& item : input) {
      if (widen) {
        Half lanes;
        for (auto& lane : lanes) lane = std::uint16_t(0x2000 + rng() % 0x3000);
        item = std::bit_cast<Vector>(lanes);
      } else {
        std::array<float, 4> lanes;
        for (auto& lane : lanes) lane = float(int(rng() % 2048) - 1024) * 0.25f;
        item = std::bit_cast<Vector>(lanes);
      }
    }
    FP::FPSR fpsr{};
    constexpr Vector canary{0xace55e75d76bef41, 0xc0000700ee133332};
    for (u32 i = 0; i < n; ++i) {
      const unsigned src = i * (pair && !widen ? 2 : 1), dst = i * (pair && widen ? 2 : 1);
      expected[dst] = convert(canary, input[src], widen, high, {}, fpsr);
      if (pair) expected[dst + widen] = convert(expected[dst], input[src + !widen], widen, true, {}, fpsr);
    }
    if (fpsr.Value()) throw std::runtime_error("inexact benchmark inputs");
    std::vector<u32> code;
    code.push_back(pair && !widen ? 0xacc10801 : 0x3cc10401);  // LDP Q1,Q2 or LDR Q1 post-index
    code.push_back((widen ? fcvtl : fcvtn) | (high ? upper : 0) | (1u << 5));
    if (pair) code.push_back(widen ? fcvtl | upper | (1u << 5) | 2 : fcvtn | upper | (2u << 5));
    code.push_back(pair && widen ? 0xac810820 : 0x3c810420);  // STP Q0,Q2 or STR Q0 post-index
    code.push_back(0xf1000442);  // SUBS X2,X2,#1
    code.push_back(0x54000001 | ((-u32(code.size()) & 0x7ffff) << 5));  // B.NE
    code.push_back(svc);
    for (u32 mode = prime ? 2 : 0; mode < 4; ++mode) {
      std::array<double, 24> ns{};
      const std::string name = std::string(prefix) + (widen ? "fcvtl" : "fcvtn") +
          (pair ? "_pair" : high ? "_hi" : "_lo") + (mode & 1 ? "_fz" : "") + (mode & 2 ? "_dn" : "");
      for (auto& t : ns) {
        const auto pc = base + 4 * cb.words.size();
        cb.words.insert(cb.words.end(), code.begin(), code.end());
        const auto run = [&](unsigned iterations) {
          jit.ClearHalt(HaltReason::UserDefined1);
          jit.SetRegister(0, reinterpret_cast<std::uintptr_t>(input.data()));
          jit.SetRegister(1, reinterpret_cast<std::uintptr_t>(output.data()));
          jit.SetRegister(2, iterations);
          jit.SetVector(0, canary);
          jit.SetFpcr(mode << 24);
          jit.SetFpsr(0);
          jit.SetPC(pc);
          if (!Has(jit.Run(), HaltReason::UserDefined1)) throw std::runtime_error("missing FCVT halt");
        };
        run(256);
        const auto start = std::chrono::steady_clock::now();
        run(n);
        t = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / count;
        if (jit.GetRegister(2) || output != expected || jit.GetFpsr()) throw std::runtime_error("conversion output " + name);
      }
      std::sort(ns.begin(), ns.end());
      std::printf("half case=%s iterations=%u layouts=%zu ns=%.3f\n", name.c_str(), count, ns.size(), (ns[11] + ns[12]) / 2);
    }
  }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc == 2 && std::string(argv[1]) == "benchmark32") {
      benchmark_a32(0, "");
      benchmark_a32(u32(Feature::AVX512F), "no512_");
      return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "benchmark") {
      benchmark(0, "");
      benchmark(0, "primed_", true);
      benchmark(u32(Feature::AVX512F), "no512_");
      benchmark(u32(Feature::F16C), "software_");
      return 0;
    }
    for (u32 disabled : {0u, u32(Feature::AVX512F), u32(Feature::F16C), ~u32(0)})
      for (bool cache : {false, true}) check(disabled, cache);
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
  }
}
