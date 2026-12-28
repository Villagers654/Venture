// SPDX-License-Identifier: GPL-3.0-or-later
// Variable NEON rounding shifts, including signed right shifts at lane boundaries.
#include <dynarmic/backend/x64/host_feature.h>
#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iterator>
#include <optional>
#include <random>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace Dynarmic;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using Vector = A64::Vector;
using Feature = Backend::X64::HostFeature;
constexpr u32 base = 0x10000, svc = 0xd4000001, sticky = 0x08000012;
constexpr u32 nzcv = 0xb0000000;

struct Callbacks final : A64::UserCallbacks, A32::UserCallbacks {
  std::vector<u32> code;
  A64::Jit* arm64 = nullptr;
  A32::Jit* arm32 = nullptr;
  std::optional<u32> MemoryReadCode(u64 p) override {
    if (p < base || (p - base) / 4 >= code.size() || p % 4) return {};
    return code[(p - base) / 4];
  }
  std::optional<u32> MemoryReadCode(u32 p) override { return MemoryReadCode(u64(p)); }
  u64 MemoryRead(u64, std::size_t) override { throw std::runtime_error("unexpected A64 read"); }
  u64 MemoryRead(u32, std::size_t) override { throw std::runtime_error("unexpected A32 read"); }
  void MemoryWrite(u64, u64, std::size_t) override { throw std::runtime_error("unexpected A64 write"); }
  void MemoryWrite(u32, u64, std::size_t) override { throw std::runtime_error("unexpected A32 write"); }
  Vector MemoryRead128(u64) override { throw std::runtime_error("unexpected read128"); }
  void MemoryWrite128(u64, Vector) override { throw std::runtime_error("unexpected write128"); }
  u64 MemoryAtomic(u64, std::size_t, A64::AtomicOp, u64, u64) override { throw std::runtime_error("unexpected atomic"); }
  Vector MemoryAtomicCompareAndSwap128(u64, Vector, Vector) override { throw std::runtime_error("unexpected CASP"); }
  void CallSVC(u32) override {
    if (arm64) arm64->HaltExecution(HaltReason::UserDefined1);
    else arm32->HaltExecution(HaltReason::UserDefined1);
  }
  void ExceptionRaised(u64, A64::Exception) override { throw std::runtime_error("A64 exception"); }
  void ExceptionRaised(u32, A32::Exception) override { throw std::runtime_error("A32 exception"); }
  void AddTicks(u64) override {}
  u64 GetTicksRemaining() override { return 1000000; }
  u64 GetCNTPCT() override { return 0; }
};

A64::UserConfig configure(Callbacks& cb, u32 disabled, bool cache) {
  A64::UserConfig cfg;
  cfg.callbacks = &cb;
  cfg.disabled_host_features = disabled;
  cfg.enable_cycle_counting = false;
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

struct Shift {
  unsigned size;
  bool is_signed;
  bool full;
  unsigned width() const { return 8u << size; }
  u64 mask() const { return ~u64(0) >> (64 - width()); }

  // A64 SRSHL/URSHL Vd,V0,Vm (scalar D when size=3 and !full).
  u32 a64(u32 dest, u32 m) const {
    const u32 shape = full ? 0x40000000 : size == 3 ? 0x50000000 : 0;
    return 0x0e205400 | shape | (u32(!is_signed) << 29) | (size << 22) | (m << 16) | dest;
  }
  // A32 VRSHL Dd,D0,Dn or Qd,Q0,Qn. Even D numbers address Q registers.
  u32 a32(u32 dest, u32 n) const {
    return 0xf2000500 | (u32(!is_signed) << 24) | (size << 20) | (n << 17) | (dest << 13) | (u32(full) << 6);
  }

  // Use explicit sign extension and the final discarded bit. Unsigned
  // arithmetic keeps the rounding increment defined even for all ones.
  u64 lane(u64 value, unsigned amount) const {
    if (amount < 128) return amount < width() ? (value << amount) & mask() : 0;
    const unsigned right = 256 - amount;
    if (right > width()) return 0;
    const u64 carry = (value >> (right - 1)) & 1;
    if (right == width()) return is_signed ? 0 : carry;
    u64 high = value >> right;
    if (is_signed && value >> (width() - 1)) high |= mask() ^ (mask() >> right);
    return (high + carry) & mask();
  }
  Vector apply(Vector data, Vector counts) const {
    Vector result{};
    for (unsigned bit = 0; bit < (full ? 128u : 64u); bit += width()) {
      const auto index = bit / 64, offset = bit % 64;
      result[index] |= lane((data[index] >> offset) & mask(), (counts[index] >> offset) & 255) << offset;
    }
    return result;
  }
};

template<class Run>
void cases(const Shift& op, Run run) {
  std::mt19937_64 rng(23);
  const u64 sign = u64(1) << (op.width() - 1);
  const u64 edges[]{0, 1, 2, 3, sign - 1, sign, sign + 1, op.mask() - 1, op.mask()};
  // Every byte input crosses every signed count in every lane. Wider
  // elements exercise extrema, random values and nonzero ignored count bits.
  for (unsigned i = 0; i < (op.size ? 6144u : 65536u); ++i) {
    Vector data{}, counts{};
    for (unsigned bit = 0; bit < 128; bit += op.width()) {
      const unsigned lane = bit / op.width();
      const unsigned row = i / 256;
      const u64 value = !op.size ? row + 31 * lane : row < std::size(edges) ? edges[row] : rng();
      const u64 amount = (rng() & ~u64(255)) | ((i + 17 * lane) & 255);
      data[bit / 64] |= (value & op.mask()) << (bit % 64);
      counts[bit / 64] |= (amount & op.mask()) << (bit % 64);
    }
    run(data, counts, i % 3, false);
    // Also use the same register as both operands for every count.
    if (i < 256) run(counts, data, i % 3, true);
  }
}

void check64(u32 disabled, bool cache) {
  Callbacks cb;
  A64::Jit jit(configure(cb, disabled, cache));
  cb.arm64 = &jit;
  unsigned checked = 0;
  for (unsigned size = 0; size < 4; ++size) for (bool sign : {false, true}) for (bool full : {false, true}) {
    const Shift op{size, sign, full};
    const auto pc = base + 4 * cb.code.size();
    for (u32 m : {1u, 0u}) for (u32 dest : {0u, 1u, 2u}) cb.code.insert(cb.code.end(), {op.a64(dest, m), svc});
    cases(op, [&](Vector data, Vector counts, u32 dest, bool same) {
      std::array<Vector, 3> regs{data, counts, Vector{~u64(0), ~u64(0)}};
      jit.ClearHalt(HaltReason::UserDefined1);
      for (unsigned r = 0; r < regs.size(); ++r) jit.SetVector(r, regs[r]);
      const auto fpsr = checked % 2 ? sticky : 0;
      jit.SetPstate(nzcv);
      jit.SetFpsr(fpsr);
      jit.SetPC(pc + 8 * (3 * same + dest));
      regs[dest] = op.apply(data, same ? data : counts);
      if (!Has(jit.Run(), HaltReason::UserDefined1) || jit.GetPstate() != nzcv || jit.GetFpsr() != fpsr ||
          jit.GetVector(0) != regs[0] || jit.GetVector(1) != regs[1] || jit.GetVector(2) != regs[2]) {
        std::fprintf(stderr, "A64 op=%08x disabled=%x cache=%d case=%u\n", op.a64(dest, !same), disabled, cache, checked);
        throw std::runtime_error("A64 rounding shift mismatch");
      }
      ++checked;
    });
  }
  std::printf("A64 shifts checked=%u disabled=%x cache=%d\n", checked, disabled, cache);
}

void check32(u32 disabled) {
  Callbacks cb;
  ExclusiveMonitor monitor(1);
  A32::UserConfig cfg;
  cfg.callbacks = &cb;
  cfg.global_monitor = &monitor;
  cfg.enable_cycle_counting = false;
  cfg.disabled_host_features = disabled;
  A32::Jit jit(cfg);
  cb.arm32 = &jit;
  unsigned checked = 0;
  for (unsigned size = 0; size < 4; ++size) for (bool sign : {false, true}) for (bool full : {false, true}) {
    const Shift op{size, sign, full};
    const auto pc = base + 4 * cb.code.size();
    for (u32 n : {1u, 0u}) for (u32 dest : {0u, 1u, 2u}) cb.code.insert(cb.code.end(), {op.a32(dest, n), 0xef000001});
    cases(op, [&](Vector data, Vector counts, u32 dest, bool same) {
      jit.ClearHalt(HaltReason::UserDefined1);
      const auto fpscr = checked % 2 ? sticky : 0;
      jit.SetCpsr(nzcv | 0x10);
      jit.SetFpscr(fpscr);
      jit.Regs()[15] = u32(pc + 8 * (3 * same + dest));
      auto& regs = jit.ExtRegs();
      regs.fill(0xdecafbad);
      std::memcpy(&regs[0], data.data(), 16);
      std::memcpy(&regs[4], counts.data(), 16);
      auto expected = regs;
      const auto result = op.apply(data, same ? data : counts);
      std::memcpy(&expected[4 * dest], result.data(), full ? 16 : 8);
      if (!Has(jit.Run(), HaltReason::UserDefined1) || regs != expected ||
          jit.Fpscr() != fpscr || (jit.Cpsr() & 0xf0000000) != nzcv) {
        std::fprintf(stderr, "A32 op=%08x disabled=%x case=%u\n", op.a32(dest, !same), disabled, checked);
        throw std::runtime_error("A32 rounding shift mismatch");
      }
      ++checked;
    });
  }
  std::printf("A32 shifts checked=%u disabled=%x\n", checked, disabled);
}

// Consume all sixteen intermediate vectors after producing the last one.
// Replay a cache worker's block in another JIT to exercise constant relocation
// as well as spills around the wider AVX2 temporaries.
void check_pressure(u32 disabled) {
  Callbacks cb;
  auto cfg = configure(cb, disabled, true);
  const auto sequence = [](auto emit) {
    for (u32 i = 0; i < 16; ++i)
      emit(Shift{i % 4, bool(i & 4), true}, 16 + i, i, (i + 1) % 16);
    for (u32 i = 0; i < 16; ++i)
      emit(Shift{3 - i % 4, !(i & 4), true}, i, 16 + i, 16 + (i + 5) % 16);
  };
  sequence([&](Shift op, u32 d, u32 n, u32 m) { cb.code.push_back(op.a64(d, m) | (n << 5)); });
  cb.code.push_back(svc);

  std::vector<std::uint8_t> record;
  cfg.portable_block_sink = [&](u64, const std::uint8_t* data, std::size_t size) { record.assign(data, data + size); };
  A64::Jit writer(cfg);
  if (!writer.PrecompileForCache(base) || record.empty()) throw std::runtime_error("shift capture");
  unsigned reads = 0, misses = 0;
  cfg.portable_block_source = [&](u64) {
    ++reads;
    return std::pair{record.data(), record.size()};
  };
  cfg.portable_block_sink = [&](u64, const std::uint8_t*, std::size_t) { ++misses; };
  A64::Jit reader(cfg);
  cb.arm64 = &reader;
  if (!reader.Precompile(base) || !reads || misses) throw std::runtime_error("shift install");

  std::mt19937_64 rng(308);
  for (unsigned i = 0; i < 1024; ++i) {
    std::array<Vector, 32> regs{};
    for (auto& v : regs) for (auto& word : v) {
      word = rng();
      if (i % 2) word = (word & 0x0707070707070707) - 0x0404040404040404;
    }
    reader.SetVectors(regs);
    reader.ClearHalt(HaltReason::UserDefined1);
    reader.SetPC(base);
    sequence([&](Shift op, u32 d, u32 n, u32 m) { regs[d] = op.apply(regs[n], regs[m]); });
    if (!Has(reader.Run(), HaltReason::UserDefined1) || reader.GetVectors() != regs)
      throw std::runtime_error("shift spill or relocation mismatch");
  }
}

std::int64_t now() {
// MinGW can expose a per-thread clock with a tick longer than a sample.
#if defined(CLOCK_THREAD_CPUTIME_ID) && !defined(_WIN32)
  timespec t{};
  if (!clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t)) return std::int64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
#endif
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A32 register loop. Alternating left and right counts stay predictable,
// and the running add keeps the next shift dependent on changing data.
void benchmark32(u32 disabled) {
  Callbacks cb;
  ExclusiveMonitor monitor(1);
  A32::UserConfig cfg;
  cfg.callbacks = &cb;
  cfg.global_monitor = &monitor;
  cfg.enable_cycle_counting = false;
  cfg.disabled_host_features = disabled;
  cfg.cold_code_region = cfg.compact_block_links = true;
  cfg.block_alignment = 1;
  A32::Jit jit(cfg);
  cb.arm32 = &jit;
  constexpr unsigned count = 65536;
  for (unsigned size = 0; size < 4; ++size) for (bool sign : {false, true}) {
    const Shift op{size, sign, true};
    std::array<Vector, 5> initial{};
    std::mt19937_64 rng(123);
    for (unsigned i : {0u, 3u, 4u}) initial[i] = {rng(), rng()};
    for (unsigned bit = 0; bit < 128; bit += op.width()) {
      const u64 amount = (bit / op.width()) % 2 ? 3 : u64(-3);
      initial[1][bit / 64] |= (amount & op.mask()) << (bit % 64);
    }
    auto expected = initial;
    for (unsigned i = 0; i < count; ++i) {
      expected[2] = op.apply(expected[0], expected[1]);
      for (unsigned j = 0; j < 2; ++j) {
        expected[3][j] += expected[4][j];
        expected[0][j] = expected[2][j] ^ expected[3][j];
      }
    }
    std::array<double, 15> samples{};
    for (auto& sample : samples) {
      const auto pc = u32(base + 4 * cb.code.size());
      cb.code.insert(cb.code.end(), {
          op.a32(2, 1), 0xf2366848, 0xf3040156,  // VRSHL Q2,Q0,Q1 / VADD.I64 Q3,Q3,Q4 / VEOR Q0,Q2,Q3
          0xe2522001, 0x1afffffa, 0xef000001});  // SUBS R2,R2,#1 / BNE / SVC
      const auto run = [&](unsigned n) {
        jit.ClearHalt(HaltReason::UserDefined1);
        jit.SetCpsr(0x10);
        jit.Regs()[15] = pc;
        jit.Regs()[2] = n;
        std::memcpy(jit.ExtRegs().data(), initial.data(), sizeof(initial));
        if (!Has(jit.Run(), HaltReason::UserDefined1) || jit.Regs()[2]) throw std::runtime_error("A32 loop exit");
      };
      run(128);
      const auto start = now();
      run(count);
      sample = double(now() - start) / count;
      if (std::memcmp(jit.ExtRegs().data(), expected.data(), sizeof(expected))) throw std::runtime_error("A32 shift benchmark result");
    }
    std::sort(samples.begin(), samples.end());
    std::printf("shift case=%sa32_vrshl_%c%u iterations=%u layouts=%zu ns=%.3f\n", disabled ? "no512_" : "",
                sign ? 's' : 'u', op.width(), count, samples.size(), samples[samples.size() / 2]);
  }
}

// A64 stream. Both counts and values are loaded from the input buffer.
void benchmark64(u32 disabled) {
  Callbacks cb;
  A64::Jit jit(configure(cb, disabled, true));
  cb.arm64 = &jit;
  constexpr unsigned count = 65536;
  std::vector<std::array<Vector, 2>> input(count);
  std::vector<Vector> output(count), expected(count);
  for (unsigned size = 0; size < 4; ++size) for (bool sign : {false, true}) for (bool fixed : {false, true}) {
    const Shift op{size, sign, true};
    std::mt19937_64 rng(188);
    for (unsigned i = 0; i < count; ++i) {
      auto& [data, counts] = input[i];
      data = {rng(), rng()};
      counts = {};
      for (unsigned bit = 0; bit < 128; bit += op.width()) {
        const auto amount = fixed ? u64(-3) : rng() % (2 * op.width() - 1) - (op.width() - 1);
        counts[bit / 64] |= (amount & op.mask()) << (bit % 64);
      }
      expected[i] = op.apply(data, counts);
    }
    std::array<double, 15> samples{};
    for (auto& sample : samples) {
      const auto pc = base + 4 * cb.code.size();
      cb.code.insert(cb.code.end(), {
          0xacc10400, op.a64(2, 1), 0x3c810422, // LDP Q0,Q1,[X0],#32 / shift V2,V0,V1 / STR Q2,[X1],#16
          0xf1000442, 0x54ffff81, svc});         // SUBS X2,X2,#1 / B.NE / SVC
      const auto run = [&](unsigned n) {
        jit.ClearHalt(HaltReason::UserDefined1);
        jit.SetRegister(0, reinterpret_cast<std::uintptr_t>(input.data()));
        jit.SetRegister(1, reinterpret_cast<std::uintptr_t>(output.data()));
        jit.SetRegister(2, n);
        jit.SetPC(pc);
        if (!Has(jit.Run(), HaltReason::UserDefined1) || jit.GetRegister(2)) throw std::runtime_error("loop exit");
      };
      run(128);
      std::fill(output.begin(), output.end(), Vector{});
      const auto start = now();
      run(count);
      sample = double(now() - start) / count;
      if (output != expected) throw std::runtime_error("shift benchmark result");
    }
    std::sort(samples.begin(), samples.end());
    std::printf("shift case=%s%crshl%u%s iterations=%u layouts=%zu ns=%.3f\n", disabled ? "no512_" : "",
                sign ? 's' : 'u', op.width(), fixed ? "_fixed" : "", count, samples.size(), samples[samples.size() / 2]);
  }
}
} // namespace

int main(int argc, char** argv) {
  try {
    if (argc == 2 && std::string_view(argv[1]) == "benchmark") {
      for (u32 disabled : {0u, u32(Feature::AVX512F)}) {
        benchmark64(disabled);
        benchmark32(disabled);
      }
      return 0;
    }
    for (u32 disabled : {0u, u32(Feature::AVX512F), u32(Feature::AVX512BW), u32(Feature::AVX2), ~u32(0)}) {
      check64(disabled, true);
      check64(disabled, false);
      check32(disabled);
      check_pressure(disabled);
    }
    return 0;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
  }
}
