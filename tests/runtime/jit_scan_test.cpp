// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic scalar searches. Guard pages turn even one speculative guest
// read beyond the stopping element into an observable callback.
#include <dynarmic/backend/x64/portable_block.h>
#include <dynarmic/interface/A64/a64.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {
using namespace Dynarmic;
using U64 = std::uint64_t;
using U32 = std::uint32_t;
using Bytes = std::vector<std::uint8_t>;
constexpr U64 pc = 0x10000;
constexpr U32 svc = 0xd4000021;
constexpr U32 initial_flags = 0xa0000000;
constexpr U64 initial_value = 0x12345678abcdef01;

void require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

struct Callbacks final : A64::UserCallbacks {
  std::vector<U32> code;
  A64::Jit* cpu = nullptr;
  U64 ticks = 0, faults = 0, address = 0, result = 0;
  bool abort = false;

  std::optional<U32> MemoryReadCode(U64 p) override {
    if (p < pc || p % 4) return {};
    const auto i = ((p - pc) % 4096) / 4;
    if (i >= code.size()) return {};
    return code[i];
  }
  U64 MemoryRead(U64 p, std::size_t) override {
    address = p;
    ++faults;
    if (abort || faults > 1) cpu->HaltExecution(HaltReason::MemoryAbort);
    return result;
  }
  void CallSVC(U32) override { cpu->HaltExecution(HaltReason::UserDefined1); }
  A64::Vector MemoryRead128(U64) override { throw std::runtime_error("read128"); }
  void MemoryWrite(U64, U64, std::size_t) override { throw std::runtime_error("write"); }
  void MemoryWrite128(U64, A64::Vector) override { throw std::runtime_error("write128"); }
  void ExceptionRaised(U64, A64::Exception) override { throw std::runtime_error("exception"); }
  void AddTicks(U64 n) override { ticks += n; }
  U64 GetTicksRemaining() override { return 1000; }
  U64 MemoryAtomic(U64, std::size_t, A64::AtomicOp, U64, U64) override { throw std::runtime_error("atomic"); }
  A64::Vector MemoryAtomicCompareAndSwap128(U64, A64::Vector, A64::Vector) override { throw std::runtime_error("atomic128"); }
  U64 GetCNTPCT() override { return 0; }
};

A64::UserConfig config(Callbacks& cb, bool grouped) {
  A64::UserConfig c;
  c.callbacks = &cb;
  c.enable_cycle_counting = false;
  c.enable_bounded_halt_polling = true;
  c.enable_register_cache = true;
  c.fastmem_pointer = 0;
  c.fastmem_address_space_bits = 64;
  c.silently_mirror_fastmem = false;
  c.recompile_on_fastmem_failure = false;
  c.cold_code_region = true;
  c.compact_block_links = true;
  c.adjacent_block_links = true;
  c.nzcv_exit_liveness = true;
  c.check_halt_on_memory_access = true;
  c.cold_memory_abort_state = A64::UserConfig::ColdAbortState::Live;
  c.block_alignment = 1;
  c.fast_dispatch_table_bits = 12;
  c.code_cache_size = 32 << 20;
  c.unroll_scan_loops = grouped;
  return c;
}

struct Pages {
  std::size_t size;
  std::uint8_t* memory;
  Pages() {
#ifdef _WIN32
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    size = info.dwPageSize;
    memory = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 3 * size, MEM_RESERVE, PAGE_NOACCESS));
    require(memory && VirtualAlloc(memory + size, size, MEM_COMMIT, PAGE_READWRITE), "guard allocation");
#else
    size = std::size_t(sysconf(_SC_PAGESIZE));
    memory = static_cast<std::uint8_t*>(mmap(nullptr, 3 * size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    require(memory != MAP_FAILED && mprotect(memory + size, size, PROT_READ | PROT_WRITE) == 0, "guard allocation");
#endif
  }
  ~Pages() {
#ifdef _WIN32
    VirtualFree(memory, 0, MEM_RELEASE);
#else
    munmap(memory, 3 * size);
#endif
  }
};

U32 load(unsigned width, int step, bool pre, unsigned base = 0, unsigned dest = 8) {
  return (width == 8 ? 0xf8400400u : width == 4 ? 0xb8400400u : 0x38400400u) |
         ((U32(step) & 511) << 12) | (pre ? 0x800 : 0) | (base << 5) | dest;
}

struct Shape {
  const char* name;
  std::vector<U32> code;
  unsigned width;
  int stride;
  bool pre;
  U64 more;
  U64 last;
  U32 during;
  U32 after;
};

std::vector<Shape> cases() {
  // Key is always 7. The comparisons below exercise both operand orders.
  return {
    {"partition", {load(8, 8, false), 0xeb01011f, 0x54ffffc3, svc}, 8, 8, false, 1, 7, 0x80000000, 0x60000000},
    {"reverse", {load(8, -8, true), 0xeb08003f, 0x54ffffc8, svc}, 8, -8, true, 1, 7, 0x20000000, 0x60000000},
    {"integers", {load(4, -4, false), 0x6b01011f, 0x54ffffc1, svc}, 4, -4, false, 0x80000001, 7, 0x30000000, 0x60000000},
    {"byte", {load(1, 1, true), 0x6b01011f, 0x54ffffc1, svc}, 1, 1, true, 255, 7, 0x20000000, 0x60000000},
    {"flags", {load(1, 1, false), 0x360fffe8, svc}, 1, 1, false, 4, 6, initial_flags, initial_flags},
    {"mask", {load(4, 4, true), 0x37ffffe8, svc}, 4, 4, true, 0x80000000, 123, initial_flags, initial_flags},
    {"sentinel", {load(8, 8, false), 0xb5ffffe8, svc}, 8, 8, false, 0xaabbccddff001234, 0, initial_flags, initial_flags},
    {"zeroes", {load(1, -1, false), 0x34ffffe8, svc}, 1, -1, false, 0, 255, initial_flags, initial_flags},
  };
}

Bytes capture(Callbacks& cb, A64::UserConfig c, bool grouped) {
  Bytes record;
  c.portable_block_sink = [&](U64 p, const std::uint8_t* bytes, std::size_t n) {
    if (p == pc) record.assign(bytes, bytes + n);
  };
  A64::Jit jit(c);
  cb.cpu = &jit;
  require(jit.Precompile(pc), "precompile");
  const auto block = Backend::X64::DeserializePortableBlock(record);
  require(block && block->fastmem.size() == (grouped ? 5 : 1), "unexpected fastmem sites");
  return record;
}

void boundary(const Shape& s, bool install) {
  Pages pages;
  Callbacks cb;
  cb.code = s.code;
  auto c = config(cb, true);
  Bytes record = capture(cb, c, true);
  unsigned recompiles = 0;
  if (install) {
    c.portable_block_source = [&](U64 p) -> std::pair<const std::uint8_t*, std::size_t> {
      if (p == pc) return {record.data(), record.size()};
      return {};
    };
    c.portable_block_sink = [&](U64 p, const auto*, auto) { recompiles += p == pc; };
  }
  A64::Jit jit(c);
  cb.cpu = &jit;
  if (install) require(jit.Precompile(pc + 4 * (s.code.size() - 1)), "move entry");
  const auto guard = U64(pages.memory + (s.stride > 0 ? 2 * pages.size : pages.size - s.width));
  // Valid final element, fault completed by the callback, then fault
  // aborted before the load. Vary the faulting position across two groups.
  for (unsigned mode = 0; mode < 3; ++mode) {
    for (unsigned n = 0; n <= 10; ++n) {
      const auto last = guard - (mode ? 0 : s.stride);
      const auto start = last - U64(s.stride) * (n + unsigned(s.pre));
      if (!mode) std::memcpy(reinterpret_cast<void*>(last), &s.last, s.width);
      for (unsigned i = 1; i <= n; ++i)
        std::memcpy(reinterpret_cast<void*>(last - U64(s.stride) * i), &s.more, s.width);
      cb.faults = 0;
      cb.result = s.last;
      cb.abort = mode == 2;
      jit.ClearHalt();
      jit.SetPC(pc);
      jit.SetPstate(initial_flags);
      jit.SetRegister(0, start);
      jit.SetRegister(1, 7);
      jit.SetRegister(8, initial_value);
      const auto halt = jit.Run();
      require(cb.faults == unsigned(mode != 0) && (!mode || cb.address == guard), "overread or missed fault");
      require(Has(halt, cb.abort ? HaltReason::MemoryAbort : HaltReason::UserDefined1), "halt reason");
      require(jit.GetPC() == (cb.abort ? pc : pc + s.code.size() * 4), "halt PC");
      require(jit.GetRegister(0) == start + U64(s.stride) * (n + !cb.abort), "pointer");
      require(jit.GetRegister(1) == 7, "key");
      require(jit.GetRegister(8) == (cb.abort ? (n ? s.more : initial_value) : s.last), "element");
      const auto flags = cb.abort ? (n ? s.during : initial_flags) : s.after;
      require((jit.GetPstate() & 0xf0000000) == flags, "NZCV");
    }
  }
  require(!recompiles, "did not reuse installed scan");
}

// Venture invalidates on the first failing scalar access. A fault in the
// tail must go through that same path. A subsequent run with a readable
// address must still use the callback, including with an old record offered.
void retryAfterFault(bool install) {
  Pages pages;
  Callbacks cb;
  const auto s = cases().front();
  cb.code = s.code;
  auto c = config(cb, true);
  c.recompile_on_fastmem_failure = true;
  auto record = capture(cb, c, true);
  if (install) {
    c.portable_block_source = [&](U64 p) -> std::pair<const std::uint8_t*, std::size_t> {
      if (p == pc) return {record.data(), record.size()};
      return {};
    };
  }
  A64::Jit jit(c);
  cb.cpu = &jit;
  const auto guard = U64(pages.memory + 2 * pages.size);
  const auto start = guard - 7 * s.width;
  for (auto p = start; p < guard; p += s.width)
    std::memcpy(reinterpret_cast<void*>(p), &s.more, s.width);
  cb.result = s.last;
  for (const bool retry : {false, true}) {
    cb.faults = 0;
    jit.ClearHalt();
    jit.SetPC(pc);
    jit.SetRegister(0, start);
    jit.SetRegister(1, 7);
    require(Has(jit.Run(), HaltReason::UserDefined1), "recovery exit");
    const auto expected = retry ? start : guard;
    require(cb.faults == 1 && cb.address == expected, "recovery address");
    require(jit.GetRegister(0) == expected + s.width && jit.GetRegister(8) == s.last, "recovery result");
    require((jit.GetPstate() & 0xf0000000) == s.after, "recovery flags");
  }
}

void rejected() {
  Callbacks cb;
  cb.code = cases()[0].code;
  capture(cb, config(cb, false), false);
  auto strict = config(cb, true);
  strict.enable_bounded_halt_polling = false;
  capture(cb, strict, false);
  auto counted = config(cb, true);
  counted.enable_cycle_counting = true;
  {
    std::array<U64, 5> data{1, 2, 3, 4, 7};
    A64::Jit jit(counted);
    cb.cpu = &jit;
    jit.SetPC(pc);
    jit.SetRegister(0, U64(data.data()));
    jit.SetRegister(1, 7);
    jit.Run();
    require(cb.ticks == 3 * data.size() + 1 && jit.GetRegister(8) == 7, "precise ticks");
  }
  cb.code[1] = 0xeb00011f; // cmp x8,x0 uses the advancing base
  capture(cb, config(cb, true), false);
  cb.code = {0xf9400000, 0xb5ffffe0, svc}; // ldr x0,[x0] has no constant stride
  capture(cb, config(cb, true), false);
}

U32 flags(U64 a, U64 b) {
  const auto difference = a - b;
  const auto overflow = ((a ^ b) & (a ^ difference)) >> 63;
  return U32(((difference >> 63) << 31) | ((difference == 0) << 30) | ((a >= b) << 29) | (overflow << 28));
}

bool taken(unsigned condition, U32 nzcv) {
  const bool n = nzcv >> 31, z = (nzcv >> 30) & 1, c = (nzcv >> 29) & 1, v = (nzcv >> 28) & 1;
  const bool even[] = {z, c, n, v, c && !z, n == v, !z && n == v};
  return even[condition / 2] != bool(condition % 2);
}

void conditions() {
  constexpr U64 high = U64{1} << 63;
  constexpr U64 values[] = {0, 1, 2, high - 1, high, high + 1, ~U64{0}};
  for (unsigned condition = 0; condition < 14; ++condition) {
    // Use uncached address, key and output registers. Alternate CMP order.
    const bool reversed = condition % 2;
    const U32 cmp = 0xeb00001fu | ((reversed ? 21 : 22) << 16) | ((reversed ? 22 : 21) << 5);
    Callbacks cb;
    cb.code = {load(8, 8, false, 13, 21), cmp, 0x54ffffc0u | condition, svc};
    auto c = config(cb, true);
    capture(cb, c, true);
    A64::Jit jit(c);
    cb.cpu = &jit;
    unsigned checks = 0;
    for (U64 key : values) {
      const auto nzcv = [&](U64 x) { return reversed ? flags(key, x) : flags(x, key); };
      for (U64 first : values) for (U64 last : values) {
        if (!taken(condition, nzcv(first)) || taken(condition, nzcv(last))) continue;
        std::array<U64, 10> data;
        data.fill(first);
        data.back() = last;
        jit.ClearHalt();
        jit.SetPC(pc);
        jit.SetRegister(13, U64(data.data()));
        jit.SetRegister(22, key);
        jit.Run();
        require(!cb.faults && jit.GetPC() == pc + 16, "condition fallthrough");
        require(jit.GetRegister(13) == U64(data.data() + data.size()), "wrong branch polarity");
        require(jit.GetRegister(21) == last && jit.GetRegister(22) == key, "uncached values");
        require((jit.GetPstate() & 0xf0000000) == nzcv(last), "exit flags");
        ++checks;
      }
    }
    require(checks != 0, "untested condition");
  }
}

void changed() {
  Callbacks cb;
  cb.code = cases()[0].code;
  auto c = config(cb, true);
  Bytes record = capture(cb, c, true);
  Bytes replacement;
  c.portable_block_sink = [&](U64 p, const std::uint8_t* bytes, std::size_t n) {
    if (p == pc) replacement.assign(bytes, bytes + n);
  };
  c.portable_block_source = [&](U64 p) -> std::pair<const std::uint8_t*, std::size_t> {
    if (p == pc) return {record.data(), record.size()};
    return {};
  };
  A64::Jit jit(c);
  cb.cpu = &jit;
  std::array<U64, 6> data{1, 2, 3, 4, 5, 6};
  const auto run = [&](unsigned end) {
    jit.ClearHalt();
    jit.SetPC(pc);
    jit.SetRegister(0, U64(data.data()));
    jit.SetRegister(1, 3);
    jit.SetRegister(2, 6);
    jit.Run();
    require(jit.GetRegister(0) == U64(data.data() + end) && jit.GetRegister(8) == end, "edited scan");
  };
  run(3);
  require(replacement.empty(), "did not install original scan");
  cb.code[1] = 0xeb02011f; // compare against X2
  jit.InvalidateCacheRange(pc + 4, 4);
  run(6);

  // The edited scan refers to the original installation's halt exit.
  // It must be captured by descriptor and rebound after a full reset.
  const auto block = Backend::X64::DeserializePortableBlock(replacement);
  require(bool(block), "did not capture edited scan");
  bool found = false;
  for (const auto& reloc : block->relocs) {
    if (reloc.target.kind == Backend::X64::PortableRefKind::UnlinkedExit && reloc.target.value == pc)
      found = true;
  }
  require(found, "lost reference to reused exit");
  jit.ClearCache();
  record.swap(replacement);
  replacement.clear();
  run(6);
  require(replacement.empty(), "did not install edited scan");
  jit.ClearHalt();
  jit.SetPC(pc);
  jit.SetRegister(0, U64(data.data()));
  jit.Step();
  require(jit.GetPC() == pc + 4 && jit.GetRegister(8) == 1, "single step");
}

void measure(const Shape& s, bool grouped) {
  Callbacks cb;
  cb.code = s.code;
  auto c = config(cb, grouped);
  Bytes bytes;
  c.portable_block_sink = [&](U64 p, const std::uint8_t* data, std::size_t n) {
    if (p == pc) bytes.assign(data, data + n);
  };
  A64::Jit jit(c);
  cb.cpu = &jit;
  require(jit.Precompile(pc), "benchmark compile");
  auto block = Backend::X64::DeserializePortableBlock(bytes);
  require(block && block->fastmem.size() == (grouped ? 5 : 1), "benchmark code path");

  std::vector<std::uint8_t> data(s.width * 4098);
  for (std::size_t i = 0; i < data.size(); i += s.width) std::memcpy(data.data() + i, &s.more, s.width);
  const auto last = U64(data.data() + (s.stride > 0 ? 4096 : 1) * s.width);
  std::memcpy(reinterpret_cast<void*>(last), &s.last, s.width);
  // A fixed end point lets the variable-length probe use the same array.
  for (unsigned n : {1u, 4u, 0u, 64u, 4096u}) {
    const auto reps = !n || n < 64 ? 32768u : (1u << 22) / n;
    const auto run = [&](unsigned i) {
      const auto length = n ? n : 1 + ((i * 2654435769u) >> 27);
      jit.ClearHalt();
      jit.SetPC(pc);
      jit.SetRegister(0, last - U64(s.stride) * (length - 1 + unsigned(s.pre)));
      jit.SetRegister(1, 7);
      jit.Run();
    };
    for (unsigned i = 0; i < 64; ++i) run(i);
    const auto start = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < reps; ++i) run(i);
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    require(cb.faults == 0 && jit.GetRegister(8) == s.last && jit.GetRegister(0) == last + (s.pre ? 0 : s.stride), "bench exit");
    std::printf("scan case=%s grouped=%d n=%u iterations=%u hot=%zu record=%zu ns=%.3f\n",
                s.name, int(grouped), n, reps, block->hot.size(), bytes.size(), ns / reps);
  }
}

void compile(bool grouped, bool eligible) {
  Callbacks cb;
  cb.code = cases()[0].code;
  if (!eligible) cb.code[0] = 0xf9400008; // plain load without a pointer step
  auto c = config(cb, grouped);
  std::size_t captured = 0, bytes = 0;
  c.portable_block_sink = [&](U64, const auto*, std::size_t n) {
    ++captured;
    bytes += n;
  };
  A64::Jit jit(c);
  cb.cpu = &jit;
  constexpr unsigned n = 2048;
  jit.ReserveBlocks(n);
  const auto start = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < n; ++i) require(jit.Precompile(pc + i * 4096), "compile batch");
  const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
  require(captured == n, "incomplete batch");
  std::printf("compile eligible=%d grouped=%d blocks=%u bytes=%zu ns=%.3f\n",
              int(eligible), int(grouped), n, bytes, ns / n);
}

} // namespace
int main(int argc, char** argv) {
  try {
    for (const auto& s : cases()) {
      std::fprintf(stderr, "checking %s\n", s.name);
      boundary(s, false);
      boundary(s, true);
    }
    // Largest positive pre-index displacement and a high bit test.
    // Keep forward branches within range for wide host operands.
    Shape wide{"wide step", {load(4, 255, true), 0x37ffffe8, svc}, 4, 255, true, 0x80000000, 123, initial_flags, initial_flags};
    boundary(wide, true);
    retryAfterFault(false);
    retryAfterFault(true);
    rejected();
    conditions();
    changed();
    const bool reverse = argc > 1 && std::string_view(argv[1]) == "--reverse";
    for (const bool eligible : {false, true}) {
      compile(reverse, eligible);
      compile(!reverse, eligible);
    }
    for (const auto& s : cases()) {
      measure(s, reverse);
      measure(s, !reverse);
    }
  } catch (const std::exception& error) {
    std::fprintf(stderr, "scan test failed: %s\n", error.what());
    return 1;
  }
}
