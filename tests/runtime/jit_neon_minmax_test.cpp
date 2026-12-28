// SPDX-License-Identifier: GPL-3.0-or-later
// Exact NEON min/max lane order, NaN precedence and cumulative exceptions.
#include <dynarmic/backend/x64/host_feature.h>
#include <dynarmic/interface/A64/a64.h>
#include <algorithm>
#include <array>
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
constexpr u32 fz = 1u << 24, dn = 1u << 25, svc = 0xd4000001, sticky = 0x08000010;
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

enum class Form { Element, Pair };
struct Op {
  const char* name;
  u32 bits;
  Form form;
  bool maximum;
  bool numeric;
};
constexpr Op ops[]{
    {"fmaxnm", 0x0e21c400, Form::Element, true, true}, {"fminnm", 0x0ea1c400, Form::Element, false, true},
    {"fmaxnmp", 0x2e21c400, Form::Pair, true, true}, {"fminnmp", 0x2ea1c400, Form::Pair, false, true},
    {"fmaxp", 0x2e21f400, Form::Pair, true, false}, {"fminp", 0x2ea1f400, Form::Pair, false, false}};

struct Shape {
  const char* name;
  u32 bits;
  unsigned lanes;
  unsigned width;

  u64 get(Vector v, unsigned i) const { return width == 64 ? v[i] : u32(v[i / 2] >> ((i % 2) * 32)); }
  void put(Vector& v, unsigned i, u64 raw) const { v[i * width / 64] |= raw << ((i * width) % 64); }
};
constexpr Shape shapes[]{{"2s", 0, 2, 32}, {"4s", 0x40000000, 4, 32}, {"2d", 0x40400000, 2, 64}};

// Compare integer representations to keep the host rounding and flush modes
// out of the model. Reversing the order of negative values also puts -0 below +0.
struct Model {
  Shape shape;
  Op op;
  u32 fpcr;
  u32 fpsr = sticky;
  const u64 sign = u64(1) << (shape.width - 1);
  const u64 normal = shape.width == 32 ? 0x00800000 : 0x0010000000000000;
  const u64 quiet = normal / 2;
  const u64 inf = sign - normal;

  bool nan(u64 a) const { return (a & ~sign) > inf; }
  bool signaling(u64 a) const { return nan(a) && !(a & quiet); }
  u64 flush(u64 a) {
    const auto magnitude = a & ~sign;
    if ((fpcr & fz) && magnitude && magnitude < normal) {
      fpsr |= 0x80;
      return a & sign;
    }
    return a;
  }
  u64 compare(u64 a, u64 b) {
    a = flush(a);
    b = flush(b);
    const bool invalid = signaling(a) || signaling(b);
    if (invalid) fpsr |= 1;
    if (nan(a) || nan(b)) {
      if (op.numeric && !invalid && nan(a) != nan(b)) return nan(a) ? b : a;
      if (fpcr & dn) return inf | quiet;
      const u64 chosen = signaling(a) ? a : signaling(b) ? b : nan(a) ? a : b;
      return chosen | quiet;
    }
    const bool less = ((a ^ b) & sign) ? (a & sign) != 0 : (a & sign) ? a > b : a < b;
    return less == op.maximum ? b : a;
  }
  Vector apply(Vector a, Vector b) {
    Vector result{};
    for (unsigned i = 0; i < shape.lanes; ++i) {
      const Vector src = i < shape.lanes / 2 ? a : b;
      const unsigned j = i * 2 % shape.lanes;
      const u64 value = op.form == Form::Pair ? compare(shape.get(src, j), shape.get(src, j + 1))
                                             : compare(shape.get(a, i), shape.get(b, i));
      shape.put(result, i, value);
    }
    return result;
  }
};

void check(u32 disabled, bool relaxed, bool cache) {
  Callbacks cb;
  A64::Jit jit(configure(cb, disabled, relaxed, cache));
  cb.jit = &jit;
  unsigned cases = 0;
  for (const auto& op : ops) for (const auto& shape : shapes) for (bool same : {false, true}) {
    const Model model{shape, op, 0};
    const u64 sign = model.sign, normal = model.normal, inf = model.inf, quiet = model.quiet;
    const std::array<u64, 16> values{
        0, sign, 1, sign | 1, normal - 1, sign | (normal - 1), normal, sign | normal,
        inf - 1, sign | (inf - 1), inf, sign | inf, inf | 3, sign | inf | 7, inf | quiet | 13, sign | inf | quiet | 19};
    const auto start = base + 4 * cb.words.size();
    const u32 bits = same ? op.bits & ~(1u << 16) : op.bits;
    for (u32 dest : {0u, 1u, 2u}) cb.words.insert(cb.words.end(), {bits | shape.bits | dest, svc});
    for (u32 mode = 0; mode < 16; ++mode) for (unsigned i = 0; i < values.size(); ++i) for (unsigned j = 0; j < values.size(); ++j) {
      const u32 fpcr = mode << 22;
      Model ref{shape, op, fpcr};
      Vector a{}, b{};
      for (unsigned k = 0; k < shape.lanes; ++k) {
        const auto x = values[(i + k * 3) % values.size()];
        const auto y = values[(j + k * 5) % values.size()];
        shape.put(a, k, op.form == Form::Element ? x : k == 0 ? values[i] : k == 1 ? values[j] : x);
        shape.put(b, k, y);
      }
      if (!shape.bits) a[1] = b[1] = 0x7f80000100000001;  // inactive SNaN and subnormal
      const Vector expected = ref.apply(a, same ? a : b);
      const unsigned dest = cases++ % 3;
      jit.ClearHalt(HaltReason::UserDefined1);
      jit.SetVector(0, a);
      jit.SetVector(1, b);
      jit.SetVector(2, {~u64(0), ~u64(0)});
      jit.SetPstate(0xb0000000);
      jit.SetFpsr(sticky);
      jit.SetFpcr(fpcr);
      jit.SetPC(start + 8 * dest);
      if (!Has(jit.Run(), HaltReason::UserDefined1)) throw std::runtime_error("missing SVC");
      Vector result = jit.GetVector(dest);
      if (relaxed && !op.numeric && !(fpcr & dn)) {
        Vector adjusted{};
        for (unsigned k = 0; k < 128 / shape.width; ++k) {
          const auto raw = shape.get(result, k);
          shape.put(adjusted, k, ref.nan(raw) && !ref.signaling(raw) && ref.nan(shape.get(expected, k))
                                     ? shape.get(expected, k) : raw);
        }
        result = adjusted;
      }
      if (result != expected || jit.GetFpsr() != ref.fpsr || jit.GetPstate() != 0xb0000000 ||
          (dest != 0 && jit.GetVector(0) != a) || (dest != 1 && jit.GetVector(1) != b)) {
        std::fprintf(stderr, "%s%s disabled=%x relaxed=%d fpcr=%x i=%u j=%u result=%llx:%llx expected=%llx:%llx fpsr=%x want=%x\n",
                     op.name, shape.name, disabled, relaxed, fpcr, i, j,
                     static_cast<unsigned long long>(result[1]), static_cast<unsigned long long>(result[0]),
                     static_cast<unsigned long long>(expected[1]), static_cast<unsigned long long>(expected[0]), jit.GetFpsr(), ref.fpsr);
        throw std::runtime_error("NEON min/max mismatch");
      }
    }
  }
  std::printf("jit_neon_minmax %u cases passed, disabled=%x relaxed=%d cache=%d\n", cases, disabled, relaxed, cache);
}

void benchmark(u32 disabled, const char* prefix) {
  Callbacks cb;
  A64::Jit jit(configure(cb, disabled, true, true));
  cb.jit = &jit;
  constexpr unsigned count = 62500;
  std::vector<Vector> input(count);
  for (const auto& op : ops) for (const auto& shape : shapes) {
    for (unsigned mode : {0u, 1u, 2u, 3u, 4u, 5u, 6u}) {
      if (mode >= 4 && !(op.maximum && op.numeric && op.form == Form::Element && shape.lanes == 4)) continue;
      const u32 fpcr = mode < 4 ? mode << 24 : 0;
      Model model{shape, op, fpcr};
      Vector b{};
      for (unsigned j = 0; j < shape.lanes; ++j) shape.put(b, j, model.inf / 2 + j);
      std::mt19937_64 rng(42);
      u64 expected = 0;
      for (auto& item : input) {
        item = {};
        const bool nan = (mode == 4 && !(rng() & 63)) || (mode == 5 && (rng() & 1)) || mode == 6;
        for (unsigned j = 0; j < shape.lanes; ++j) {
          u64 value = (model.inf / 2 - model.normal) + (rng() & (2 * model.normal - 1));
          if (!j && nan) value = model.inf | model.quiet;
          shape.put(item, j, value);
        }
        expected += model.apply(item, b)[0];
      }
      std::array<double, 24> samples{};
      for (auto& ns : samples) {
        const auto pc = base + 4 * cb.words.size();
        cb.words.insert(cb.words.end(), {
            0x3cc10400, op.bits | shape.bits | 2, 0x4e083c48,  // LDR Q0,[X0],#16 / op V2 / UMOV X8,V2.D[0]
            0x8b080084, 0xf10004a5, 0x54ffff61, svc});        // ADD X4,X4,X8 / SUBS X5,X5,#1 / B.NE
        const auto run = [&](unsigned n) {
          jit.ClearHalt(HaltReason::UserDefined1);
          jit.SetRegister(0, reinterpret_cast<std::uintptr_t>(input.data()));
          jit.SetRegister(4, 0);
          jit.SetRegister(5, n);
          jit.SetVector(1, b);
          jit.SetFpcr(fpcr);
          jit.SetPC(pc);
          jit.Run();
        };
        run(256);
        const auto start = std::chrono::steady_clock::now();
        run(count);
        ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / count;
        if (jit.GetRegister(4) != expected || jit.GetRegister(5)) throw std::runtime_error("min/max checksum");
      }
      std::sort(samples.begin(), samples.end());
      constexpr const char* modes[]{"", "_fz", "_dn", "_fzdn", "_nan1in64", "_nanhalf", "_nanall"};
      std::printf("fpnm case=%s%s%s%s iterations=%u layouts=%zu ns=%.3f\n", prefix, op.name, shape.name,
                  modes[mode], count, samples.size(), (samples[11] + samples[12]) / 2);
    }
  }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc == 2 && std::string(argv[1]) == "benchmark") {
      benchmark(0, "");
      benchmark(u32(Feature::AVX512F), "no512_");
      benchmark(~u32(0), "sse2_");
      return 0;
    }
    for (u32 disabled : {0u, u32(Feature::AVX512F), ~u32(0)})
      for (bool cache : {false, true}) for (bool relaxed : {false, true}) check(disabled, relaxed, cache);
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
  }
}
