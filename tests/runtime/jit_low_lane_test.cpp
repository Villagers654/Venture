// Exact lane-extraction fixtures: poisoned upper lanes, shared source uses,
// integer and scalar-FP consumers. Expected bits are independent of the JIT.
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/backend/x64/host_feature.h>
#include <dynarmic/interface/exclusive_monitor.h>
#include <tests/A32/testenv.h>
#include <algorithm>
#include <bit>
#include <cstring>
#include <array>
#include <chrono>
#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>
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
// Reuse the translator for each fixed optimizer/memory configuration. Every
// fixture still resets and checks its full architectural state.
struct Cpu {
  Callbacks cb;
  A64::Jit jit;
  static A64::UserConfig configuration(Callbacks& cb, bool alias, bool passes, bool cache, bool halt_check) {
    A64::UserConfig config;
    config.callbacks = &cb;
    config.enable_cycle_counting = false;
    config.check_halt_on_memory_access = halt_check;
    config.enable_register_cache = cache;
    if (cache) { config.fastmem_pointer = 0; config.fastmem_address_space_bits = 64; config.silently_mirror_fastmem = false; }
    config.code_cache_size = 16 * 1024 * 1024;
    config.optimizations = passes ? all_safe_optimizations : no_optimizations;
    if (alias) config.optimizations |= OptimizationFlag::LowLaneAliasing;
    else config.optimizations &= ~OptimizationFlag::LowLaneAliasing;
    return config;
  }
  Cpu(bool alias, bool passes, bool cache, bool halt_check)
      : jit(configuration(cb, alias, passes, cache, halt_check)) { cb.jit = &jit; }
  void program(std::vector<std::uint32_t> words) {
    if (cb.words != words) {
      cb.words = std::move(words);
      jit.ClearCache();
    }
    jit.ClearHalt(HaltReason::UserDefined1);
  }
};
void fixture(Cpu& cpu, bool fp, bool nan, std::uint32_t bits, std::uint32_t fpcr) {
  auto& cb = cpu.cb;
  auto& jit = cpu.jit;
  cpu.program(fp ? std::vector<std::uint32_t>{
      0x1e212802, // fadd s2,s0,s1
      0x1e240843, // fmul s3,s2,s4
      0x1e260040, 0x1e260061, 0x1e260002, // fmov w0,s2; w1,s3; w2,s0
      0xd4000021} : std::vector<std::uint32_t>{
      0x1e260000, // fmov w0,s0
      0x11000401, // add w1,w0,#1
      0x1e270022, // fmov s2,w1
      0x0e0c3c02, 0x0e143c03, 0x0e1c3c04, // umov w2..4,v0.s[1..3]
      0x1e260005, // fmov w5,s0 (original vector still live)
      0x4f07e7e3, // movi v3.16b,#0xff
      0x4e041c03, // ins v3.s[0],w0
      0xd4000021});
  std::array<std::uint64_t,31> expected_x;
  std::array<A64::Vector,32> expected_v;
  for (unsigned i=0;i<31;++i) { expected_x[i]=0xfedcba9800000000ull+i; jit.SetRegister(i,expected_x[i]); }
  for (unsigned i=0;i<32;++i) { expected_v[i]={0x0123456789abcdefull+i,0xfedcba9876543210ull-i}; }
  expected_v[0]={0x1122334400000000ull|bits,0x99aabbcc55667788ull};
  expected_v[1]={0xdeadbeef40100000ull,0xa5a5a5a55a5a5a5aull}; // 2.25f, dirty upper lanes
  expected_v[4]={0x0123456740000000ull,0xabcdef0123456789ull}; // 2.0f
  for(unsigned i=0;i<32;++i) jit.SetVector(i,expected_v[i]);
  auto fpsr=std::uint32_t{0x08000010};
  jit.SetFpcr(fpcr); jit.SetFpsr(fpsr); jit.SetPstate(0xa0000000); jit.SetSP(0x40000); jit.SetPC(base);
  if (fp) {
    // 1.5 + 2.25 = 3.75; 3.75 * 2 = 7.5, exact in every rounding mode.
    auto add=std::uint32_t{0x40700000},mul=std::uint32_t{0x40f00000};
    if(nan) {
      // A64 quiets this signaling NaN; DN selects the architectural default.
      add=mul=(fpcr & (1u<<25)) ? 0x7fc00000 : (bits | 0x00400000);
      fpsr |= 1;
    }
    expected_x[0]=add; expected_x[1]=mul; expected_x[2]=bits;
    expected_v[2]={add,0}; expected_v[3]={mul,0};
  } else {
    expected_x[0]=bits; expected_x[1]=std::uint32_t(bits+1);
    expected_x[2]=0x11223344; expected_x[3]=0x55667788; expected_x[4]=0x99aabbcc; expected_x[5]=bits;
    expected_v[2]={std::uint32_t(bits+1),0};
    expected_v[3]={0xffffffff00000000ull|bits,0xffffffffffffffffull};
  }
  const auto reason=jit.Run();
  require(Has(reason,HaltReason::UserDefined1),"SVC halt");
  for(unsigned i=0;i<31;++i) require(jit.GetRegister(i)==expected_x[i],"GPR bits");
  for(unsigned i=0;i<32;++i) require(jit.GetVector(i)==expected_v[i],"vector bits");
  require(jit.GetPC()==base+4*cb.words.size(),"exit PC");
  require(jit.GetSP()==0x40000 && jit.GetPstate()==0xa0000000,"SP/NZCV");
  require(jit.GetFpcr()==fpcr && jit.GetFpsr()==fpsr,"FPCR/FPSR");
}
// Scalar ops whose source's other lanes hold signaling NaNs: no lane but the
// low one may reach an x86 instruction that raises Invalid (FPSR.IOC).
void upper_snan_fixture(Cpu& cpu, std::uint32_t fpcr) {
  auto& jit = cpu.jit;
  cpu.program({0x1e21c002, 0x1e254003, // fsqrt s2,s0; frintm s3,s0
              0x1e61c0c5, 0x1e6540c7, // fsqrt d5,d6; frintm d7,d6
              0xd4000021});
  std::array<A64::Vector,32> expected_v;
  for (unsigned i=0;i<32;++i) expected_v[i]={0x0123456789abcdefull+i,0xfedcba9876543210ull-i};
  expected_v[0]={0x7fa1234540800000ull,0x7fa123457fa12345ull}; // 4.0f under three SNaN lanes
  expected_v[6]={0x4010000000000000ull,0x7ff4000000000001ull}; // 4.0 under an SNaN lane
  for(unsigned i=0;i<32;++i) jit.SetVector(i,expected_v[i]);
  const std::uint32_t fpsr=0x08000000;
  jit.SetFpcr(fpcr); jit.SetFpsr(fpsr); jit.SetPC(base);
  expected_v[2]={0x40000000,0}; expected_v[3]={0x40800000,0};
  expected_v[5]={0x4000000000000000ull,0}; expected_v[7]={0x4010000000000000ull,0};
  require(Has(jit.Run(),HaltReason::UserDefined1),"SVC halt");
  for(unsigned i=0;i<32;++i) require(jit.GetVector(i)==expected_v[i],"upper-lane SNaN vector bits");
  require(jit.GetFpsr()==fpsr,"upper-lane SNaN FPSR");
}

using u32 = std::uint32_t;
using u64 = std::uint64_t;

enum class Kind { Widen, Min, Max, Mask, Pair, Add };
struct Reduction {
  const char* name;
  u32 opcode;
  Kind kind;
  bool sign = false;
};

constexpr Reduction reductions[]{
    {"saddlv", 0x0e303800, Kind::Widen, true}, {"uaddlv", 0x2e303800, Kind::Widen},
    {"sminv", 0x0e31a800, Kind::Min, true}, {"uminv", 0x2e31a800, Kind::Min},
    {"smaxv", 0x0e30a800, Kind::Max, true}, {"umaxv", 0x2e30a800, Kind::Max},
    {"saddlp", 0x0e202800, Kind::Pair, true}, {"uaddlp", 0x2e202800, Kind::Pair},
    {"mask", 0x2e30a800, Kind::Mask}, {"addv", 0x0e31b800, Kind::Add}};

u64 mask(unsigned width) { return width == 64 ? ~u64(0) : (u64(1) << width) - 1; }

// Independent scalar model. A D input ignores the top 64 bits. Long sums
// return twice the element width. Every result clears all remaining bits.
A64::Vector reduce(Reduction op, unsigned width, unsigned lanes, A64::Vector data) {
  A64::Vector pairs{};
  std::int64_t result = 0;
  for (unsigned i = 0; i < lanes; ++i) {
    const auto raw = (data[i * width / 64] >> (i * width % 64)) & mask(width);
    const bool negative = raw >> (width - 1);
    std::int64_t value = static_cast<std::int64_t>(raw);
    if (op.sign && negative) value -= std::int64_t(1) << width;
    if (op.kind == Kind::Mask) value = negative ? mask(width) : 0;
    if (op.kind == Kind::Pair) {
      if (i % 2 == 0) result = value;
      else {
        const auto bit = (i - 1) * width;
        pairs[bit / 64] |= (u64(result + value) & mask(width * 2)) << (bit % 64);
      }
    } else if (op.kind == Kind::Widen || op.kind == Kind::Add) {
      result += value;
    } else if (!i || (op.kind == Kind::Min ? value < result : value > result)) {
      result = value;
    }
  }
  if (op.kind == Kind::Pair) return pairs;
  return {u64(result) & mask(op.kind == Kind::Widen ? width * 2 : width), 0};
}

// Check each signed predicate lane directly, including the doubleword forms
// and register-register compares with equal inputs and opposite signs.
unsigned comparison_checks(A64::Jit& jit, Callbacks& cb, std::mt19937_64& rng) {
  constexpr u32 cmlt_zero = 0x0e20a800, cmge_zero = 0x2e208800, cmge_v2 = 0x0e223c00;
  unsigned cases = 0;
  for (u32 op : {cmlt_zero, cmge_zero, cmge_v2}) for (u32 size = 0; size < 4; ++size) for (bool q : {false, true}) {
    if (!q && size == 3) continue;
    const unsigned width = 8u << size, lanes = (q ? 128 : 64) / width;
    const u64 sign = u64(1) << (width - 1);
    const u32 shape = size << 22 | u32(q) << 30;
    for (u32 dest : {0u, 1u}) {
      const auto pc = base + 4 * cb.words.size();
      cb.words.insert(cb.words.end(), {op | shape | dest, 0xd4000001});
      for (unsigned i = 0; i < 256; ++i) {
        const A64::Vector data = i ? A64::Vector{rng(), rng()} : A64::Vector{};
        const A64::Vector rhs = i % 8 ? A64::Vector{rng(), rng()} : data;
        A64::Vector expected{};
        for (unsigned j = 0; j < lanes; ++j) {
          const unsigned word = j * width / 64, shift = j * width % 64;
          const u64 a = (data[word] >> shift) & mask(width);
          const u64 b = op == cmge_v2 ? (rhs[word] >> shift) & mask(width) : 0;
          if (op == cmlt_zero ? (a & sign) != 0 : (a ^ sign) >= (b ^ sign))
            expected[word] |= mask(width) << shift;
        }
        jit.SetVector(0, data);
        jit.SetVector(1, {~u64(0), ~u64(0)});
        jit.SetVector(2, rhs);
        jit.SetPC(pc);
        jit.ClearHalt(HaltReason::UserDefined1);
        require(Has(jit.Run(), HaltReason::UserDefined1), "compare SVC");
        require(jit.GetVector(dest) == expected && jit.GetVector(2) == rhs, "signed vector compare");
        ++cases;
      }
    }
  }
  return cases;
}

void reduction_checks(bool baseline, bool cache) {
  Callbacks cb;
  auto config = Cpu::configuration(cb, !baseline, true, cache, true);
  if (baseline) config.disabled_host_features = ~u32(0);
  A64::Jit jit(config);
  cb.jit = &jit;
  std::mt19937_64 rng(42);
  unsigned cases = 0;
  for (auto op : reductions) for (u32 size = 0; size < 3; ++size) for (bool q : {false, true}) {
    if (!q && size == 2 && op.kind != Kind::Pair) continue;
    const unsigned width = 8u << size, lanes = (q ? 128 : 64) / width;
    const u32 shape = size << 22 | u32(q) << 30;
    for (u32 dest : {0u, 1u}) {
      const auto pc = base + 4 * cb.words.size();
      if (op.kind == Kind::Mask) cb.words.push_back(0x0e20a800 | shape);  // CMLT V0,V0,#0
      cb.words.insert(cb.words.end(), {op.opcode | shape | dest, 0xd4000001});
      for (unsigned i = 0; i < 256; ++i) {
        A64::Vector data{rng(), rng()};
        if (i < 6) {
          constexpr u64 edges[]{0, ~u64(0), 0x8080808080808080, 0x7fff7fff7fff7fff, 0x8000000080000000, 0x7fffffff7fffffff};
          data = {edges[i], edges[i]};
        } else if (i < 6 + lanes * 2) {
          const unsigned lane = (i - 6) / 2;
          data = {0, 0};
          data[lane * width / 64] = (mask(width) >> (i & 1)) << (lane * width % 64);
        }
        jit.SetVector(0, data);
        jit.SetVector(1, {~u64(0), ~u64(0)});
        jit.SetPstate(0xb0000000);
        jit.SetFpsr(0x08000011);
        jit.SetPC(pc);
        jit.ClearHalt(HaltReason::UserDefined1);
        require(Has(jit.Run(), HaltReason::UserDefined1), "reduction SVC");
        const A64::Vector expected = reduce(op, width, lanes, data);
        if (jit.GetVector(dest) != expected)
          throw std::runtime_error(std::string(op.name) + " reduction case " + std::to_string(cases));
        if (dest != 0 && op.kind != Kind::Mask) require(jit.GetVector(0) == data, "reduction changed source");
        require(jit.GetPstate() == 0xb0000000 && jit.GetFpsr() == 0x08000011, "reduction changed flags");
        ++cases;
      }
    }
  }
  cases += comparison_checks(jit, cb, rng);
  std::printf("jit_neon_reductions: %u cases passed, baseline=%d cache=%d\n", cases, baseline, cache);
}

enum class Narrow { Unsigned, Signed, ToUnsigned };
struct NarrowOp {
  Narrow kind;
  const char* name;
  u32 a64;
  u32 a32;
};
constexpr NarrowOp narrows[]{
    {Narrow::Unsigned, "uqxtn", 0x2e214820, 0xf3b202c2},
    {Narrow::Signed, "sqxtn", 0x0e214820, 0xf3b20282},
    {Narrow::ToUnsigned, "sqxtun", 0x2e212820, 0xf3b20242},
};
constexpr u32 qc = 1u << 27;
constexpr u64 poison = 0x57a9658cda0b3c6full;

// Compute each destination lane in isolation. Only the scalar lane can
// affect QC in a scalar instruction, even if every other lane overflows.
std::pair<u64, u32> narrow_result(Narrow kind, unsigned width, A64::Vector data, bool scalar = false) {
  const unsigned bits = width / 2;
  const std::int64_t limit = std::int64_t{1} << (bits - 1);
  u64 result = 0;
  u32 flags = 0;
  for (unsigned i = 0; i < (scalar ? 1u : 128 / width); ++i) {
    const u64 raw = (data[i * width / 64] >> (i * width % 64)) & mask(width);
    u64 value;
    if (kind == Narrow::Unsigned) {
      value = std::min(raw, mask(bits));
      if (value != raw) flags = qc;
    } else {
      const auto sign = u64{1} << (width - 1);
      const auto x = std::bit_cast<std::int64_t>((raw ^ sign) - sign);
      const auto clipped = kind == Narrow::Signed
          ? std::clamp(x, -limit, limit - 1)
          : std::clamp<std::int64_t>(x, 0, mask(bits));
      if (x != clipped) flags = qc;
      value = u64(clipped) & mask(bits);
    }
    result |= value << (i * bits);
  }
  return {result, flags};
}

A64::Vector narrow_input(unsigned width, unsigned index, std::mt19937_64& random) {
  const auto top = mask(width / 2);
  const auto sign = (top + 1) / 2;
  const auto full = mask(width);
  const u64 edges[]{0, 1, sign - 1, sign, top - 1, top, top + 1, full / 2, full / 2 + 1,
                    full - sign, full - sign + 1, full - 1, full};
  const auto lanes = 128 / width;
  if (index >= std::size(edges) * lanes) return {random(), random()};
  // Poison one lane at a time, including the last lane of each vector.
  const unsigned lane = index % lanes;
  A64::Vector data{};
  data[lane * width / 64] = edges[index / lanes] << (lane * width % 64);
  return data;
}

void narrow_checks(u32 disabled) {
  Callbacks cb;
  auto config = Cpu::configuration(cb, true, true, true, true);
  config.disabled_host_features = disabled;
  A64::Jit jit(config);
  cb.jit = &jit;
  ArmTestEnv env;
  A32::UserConfig arm;
  arm.callbacks = &env;
  arm.disabled_host_features = disabled;
  A32::Jit jit32(arm);
  std::mt19937_64 random(0x44);
  unsigned checks = 0;
  for (auto op : narrows) for (unsigned size = 0; size < 3; ++size) {
    const unsigned width = 16u << size;
    for (auto shape : {0u, 0x40000000u, 0x50000000u}) for (u32 dest : {0u, 1u}) {
      const auto pc = base + 4 * cb.words.size();
      cb.words.insert(cb.words.end(), {op.a64 | (size << 22) | shape | dest, 0xd4000001});
      for (unsigned i = 0; i < 256; ++i) {
        const auto input = narrow_input(width, i, random);
        const auto [out, flags] = narrow_result(op.kind, width, input, shape == 0x50000000u);
        const auto status = u32(0x11 | ((i == 1 || i >= 240) ? qc : 0));
        const A64::Vector expected = shape == 0x40000000u
            ? A64::Vector{dest ? input[0] : poison, out} : A64::Vector{out, 0};
        jit.ClearHalt(HaltReason::UserDefined1);
        jit.SetVector(0, {poison, ~poison});
        jit.SetVector(1, input);
        jit.SetFpsr(status);
        jit.SetPC(pc);
        jit.Run();
        require(jit.GetVector(dest) == expected, "A64 narrow bits");
        if (!dest) require(jit.GetVector(1) == input, "A64 narrow input");
        require(jit.GetFpsr() == (status | flags), "A64 narrow QC");
        ++checks;
      }
    }
    for (u32 dest : {0u, 2u, 3u}) {
      const auto pc = u32(env.code_mem.size() * 4);
      env.code_mem.insert(env.code_mem.end(), {op.a32 | (size << 18) | (dest << 12), 0xeafffffe});
      for (unsigned i = 0; i < 256; ++i) {
        const auto input = narrow_input(width, i, random);
        const auto [out, flags] = narrow_result(op.kind, width, input);
        const auto status = u32(0x11 | ((i == 1 || i >= 240) ? qc : 0));
        jit32.ExtRegs().fill(0xa55a1234);
        std::memcpy(&jit32.ExtRegs()[4], input.data(), sizeof(input));
        auto expected = jit32.ExtRegs();
        std::memcpy(&expected[2 * dest], &out, sizeof(out));
        jit32.Regs()[15] = pc;
        jit32.SetFpscr(status);
        jit32.SetCpsr(0x1d0);
        env.ticks_left = 1;
        jit32.Run();
        require(jit32.ExtRegs() == expected, "A32 narrow bits");
        require(jit32.Fpscr() == (status | flags), "A32 narrow QC");
        ++checks;
      }
    }
  }
  std::printf("narrow checks=%u disabled=%x\n", checks, disabled);
}

void narrow_benchmark(u32 disabled) {
  Callbacks cb;
  auto config = Cpu::configuration(cb, true, true, true, true);
  config.disabled_host_features = disabled;
  config.enable_bounded_halt_polling = config.nzcv_exit_liveness = true;
  config.block_alignment = 1;
  A64::Jit jit(config);
  cb.jit = &jit;
  constexpr unsigned count = 32'768;
  std::mt19937_64 rng(82);
  std::vector<A64::Vector> data(count);
  for (auto& item : data) item = {rng(), rng()};
  for (auto op : narrows) for (unsigned size = 0; size < 3; ++size) {
    const auto width = 16u << size;
    u64 expected = 0;
    for (const auto& input : data) expected += narrow_result(op.kind, width, input).first;
    std::array<double, 24> ns{};
    for (auto& sample : ns) {
      const auto pc = base + cb.words.size() * 4;
      cb.words.insert(cb.words.end(), {
          0x3cc10401, op.a64 | (size << 22), 0x4e083c08, 0x8b080084, // LDR Q1, narrow into V0, UMOV, ADD
          0xf10004a5, 0x54ffff61, 0xd4000001}); // SUBS X5,X5,#1, B.NE loop, SVC
      const auto run = [&](unsigned n) {
        jit.ClearHalt(HaltReason::UserDefined1);
        jit.SetRegister(0, reinterpret_cast<std::uintptr_t>(data.data()));
        jit.SetRegister(4, 0);
        jit.SetRegister(5, n);
        jit.SetFpsr(0);
        jit.SetPC(pc);
        jit.Run();
      };
      run(128);
      const auto start = std::chrono::steady_clock::now();
      run(count);
      sample = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / count;
      require(jit.GetRegister(4) == expected && jit.GetRegister(5) == 0 && jit.GetFpsr() == qc, "narrow checksum");
    }
    std::sort(ns.begin(), ns.end());
    std::printf("narrow op=%s%u disabled=%x count=%u layouts=%zu ns=%.3f\n",
                op.name, width, disabled, count, ns.size(), (ns[11] + ns[12]) / 2);
  }
}

void reduction_benchmarks(const char* prefix, u32 disabled) {
  Callbacks cb;
  auto config = Cpu::configuration(cb, true, true, true, true);
  config.disabled_host_features = disabled;
  config.enable_bounded_halt_polling = config.nzcv_exit_liveness = true;
  config.cold_code_region = config.compact_block_links = config.adjacent_block_links = true;
  config.block_alignment = 1;
  A64::Jit jit(config);
  cb.jit = &jit;
  constexpr unsigned count = 62500;
  std::mt19937_64 rng(42);
  std::vector<A64::Vector> data(count);
  for (auto& item : data) item = {rng(), rng()};
  for (auto op : reductions) for (u32 size = 0; size < 3; ++size) for (bool q : {false, true}) {
    if (!q && size == 2 && op.kind != Kind::Pair) continue;
    if (disabled && disabled != ~u32(0) && size != 2) continue;
    const unsigned width = 8u << size, lanes = (q ? 128 : 64) / width;
    const u32 shape = size << 22 | u32(q) << 30;
    u64 expected = 0;
    for (const auto& item : data) expected += reduce(op, width, lanes, item)[0];
    std::array<double, 24> samples{};
    for (auto& ns : samples) {
      const auto pc = base + 4 * cb.words.size();
      cb.words.push_back(0x3cc10400);  // LDR Q0,[X0],#16
      if (op.kind == Kind::Mask) cb.words.push_back(0x0e20a800 | shape);  // CMLT V0,V0,#0
      cb.words.insert(cb.words.end(), {
          op.opcode | shape | 1, 0x4e083c28, 0x8b080084,  // reduce into V1, UMOV X8,V1.D[0], ADD X4,X4,X8
          0xf10004a5, op.kind == Kind::Mask ? 0x54ffff41u : 0x54ffff61u, 0xd4000001});  // SUBS X5,X5,#1, B.NE loop, SVC
      const auto run = [&](unsigned n) {
        jit.ClearHalt(HaltReason::UserDefined1);
        jit.SetRegister(0, reinterpret_cast<std::uintptr_t>(data.data()));
        jit.SetRegister(4, 0);
        jit.SetRegister(5, n);
        jit.SetPC(pc);
        jit.Run();
      };
      run(256);
      const auto start = std::chrono::steady_clock::now();
      run(count);
      ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / count;
      require(jit.GetRegister(4) == expected && jit.GetRegister(5) == 0, "reduction checksum");
    }
    std::sort(samples.begin(), samples.end());
    const auto median = (samples[samples.size() / 2] + samples[samples.size() / 2 - 1]) / 2;
    std::printf("neon case=%s%s%u%c iterations=%u layouts=%zu ns=%.3f\n",
                prefix, op.name, lanes, "bhs"[size], count, samples.size(), median);
  }
}
}
int main(int argc, char** argv) {
 try {
  if (argc == 2 && std::string(argv[1]) == "reductions") {
    for (bool baseline : {false, true}) for (bool cache : {false, true}) reduction_checks(baseline, cache);
    reduction_benchmarks("", 0);
    reduction_benchmarks("sse2_", ~u32(0));
    reduction_benchmarks("no512_", u32(Backend::X64::HostFeature::AVX512F));
    return 0;
  }
  if (argc == 2 && std::string(argv[1]) == "narrow") {
    for (auto disabled : {0u, ~u32(0)}) {
      narrow_checks(disabled);
      narrow_benchmark(disabled);
    }
    return 0;
  }
  require(argc == 1, "usage: jit_low_lane_test [reductions|narrow]");
  unsigned cases=0;
  for(bool passes:{false,true}) for(bool alias:{false,true}) for(bool cache:{false,true}) {
   Cpu scalar(alias,passes,cache,true), upper(alias,passes,cache,false);
   for(unsigned rm=0;rm<4;++rm) for(unsigned control=0;control<4;++control) {
    const auto fpcr=(rm<<22)|(control<<24);
    for(auto bits:{0u,1u,0x80000000u,0x7f800000u,0x7fa12345u,0xffcabcdeu}) {
     fixture(scalar,false,false,bits,fpcr);++cases;
    }
    fixture(scalar,true,false,0x3fc00000,fpcr);++cases;
    fixture(scalar,true,true,0x7fa12345,fpcr);++cases;
    upper_snan_fixture(upper,fpcr);++cases;
   }
  }
  std::printf("low-lane fixtures: %u passed; alias and optimizer on/off, both memory modes, independent full-state expectations\n",cases);
  return 0;
 } catch(const std::exception& e) {std::fprintf(stderr,"%s\n",e.what());return 1;}
}
