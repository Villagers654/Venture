#include "cpu/portable_cache.h"
#include "cpu/cache_backlog.h"
#include "cpu/jit_backend.h"
#if VENTURE_JIT_PORTABLE_BLOCKS
#include <dynarmic/backend/x64/shared_code.h>
#endif
#include "common/environment.h"
#include "common/file_ops.h"
#include "common/game_cache.h"
#include "common/log.h"
#include "common/paths.h"
#include "core/linker.h"
#include "core/process.h"
#include "platform/cpu_affinity.h"
#include "platform/thread_priority.h"
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <semaphore>
#include <shared_mutex>
#include <array>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#include <boost/unordered/unordered_flat_map.hpp>
#include <boost/unordered/unordered_flat_set.hpp>
#define LZ4_STATIC_LINKING_ONLY  // LZ4_attach_dictionary
#include <lz4.h>
#if defined(__x86_64__) || defined(_M_X64)
#include "platform/process_info.h"
#include <dynarmic/backend/x64/host_feature.h>
#include <cpuid.h>
#endif
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace venture {
namespace {
// The backend's portable block statistics, for the periodic cache report.
std::string stats_report() {
#if VENTURE_JIT_PORTABLE_BLOCKS
  return jit_backend::portable::PortableStatsReport();
#else
  return {};
#endif
}

constexpr char kMagic[4] = {'V', 'P', 'C', '6'};
// Records are LZ4-compressed against a dictionary: the first record of every file (this
// descriptor), the first 64 KiB of blocks it stored. Blocks are a few hundred bytes, too
// small to compress well alone (1.3x); with the dictionary they shrink 1.65x.
constexpr std::uint64_t kDictionaryDescriptor = ~0ull;
constexpr std::size_t kDictionarySize = 64 * 1024;
// A mark (mark_explored): every block record before it has had its successors explored by
// background translation, except the descriptors it lists (u64 each). The last one counts.
constexpr std::uint64_t kExploredDescriptor = ~1ull;
// One title's whole-library translation fits; titles in a library share kTotalLimit.
constexpr std::uint64_t kFileLimit = 4ull * 1024 * 1024 * 1024;
constexpr std::uint64_t kTotalLimit = 24ull * 1024 * 1024 * 1024;
constexpr std::uint32_t kRecordLimit = 4 * 1024 * 1024;

std::uint64_t fnv(std::uint64_t h, const void* data, std::size_t size) {
  const auto* p = static_cast<const std::uint8_t*>(data);
  for (std::size_t i = 0; i < size; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
  return h;
}
std::uint64_t fnv(std::uint64_t h, std::string_view s) { return fnv(h, s.data(), s.size()); }
// A record's integrity check: eight bytes per step, as installs read it on the guest thread.
std::uint32_t check(const std::uint8_t* p, std::size_t size) {
  // Four independent lanes: every install checks its record, so the multiply chain must not serialize.
  std::uint64_t lane[4] = {0x9e3779b97f4a7c15ull ^ size, 0xc2b2ae3d27d4eb4full, 0x165667b19e3779f9ull, 0x27d4eb2f165667c5ull};
  std::size_t i = 0;
  for (; i + 32 <= size; i += 32) {
    for (int k = 0; k < 4; ++k) {
      std::uint64_t w;
      std::memcpy(&w, p + i + 8 * k, 8);
      lane[k] = (lane[k] ^ w) * 0xff51afd7ed558ccdull;
      lane[k] ^= lane[k] >> 32;
    }
  }
  std::uint64_t h = lane[0] ^ (lane[1] * 0x100000001b3ull) ^ (lane[2] * 0xff51afd7ed558ccdull) ^ (lane[3] * 0xc4ceb9fe1a85ec53ull);
  for (; i + 8 <= size; i += 8) {
    std::uint64_t w;
    std::memcpy(&w, p + i, 8);
    h = (h ^ w) * 0xff51afd7ed558ccdull;
    h ^= h >> 32;
  }
  for (; i < size; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
  h ^= h >> 29;
  return std::uint32_t(h);
}

// Everything the machine code depends on besides the guest code: the runtime
// build, the JIT options and the host CPU's features.
std::uint64_t fingerprint() {
  std::uint64_t h = 0xcbf29ce484222325ull;
  // Blocks call runtime functions by their offset in the image, which any rebuild may move.
  std::error_code error;
  const auto exe = paths::executable();
  const auto size = std::filesystem::file_size(exe, error);
  const auto time = std::filesystem::last_write_time(exe, error).time_since_epoch().count();
  h = fnv(h, &size, sizeof(size));
  h = fnv(h, &time, sizeof(time));
  // The options that change emitted code (cpu/dynarmic_backend.cpp).
  for (const char* name : {"VENTURE_HLE_THUNK_METADATA", "VENTURE_JIT_ADDRESS_FOLD", "VENTURE_JIT_ADJACENT_LINKS",
                           "VENTURE_JIT_BIASED_STATE", "VENTURE_JIT_BLOCK_ALIGN", "VENTURE_JIT_BOUNDED_HALT",
                           "VENTURE_JIT_COLD_ABORT_STATE", "VENTURE_JIT_COLD_REGION", "VENTURE_JIT_COMPACT_LINKS", "VENTURE_JIT_DEFER_IC", "VENTURE_JIT_DISABLED_HOST_FEATURES",
                           "VENTURE_JIT_DIRECT_CONDITIONS", "VENTURE_JIT_DISPATCH_BITS", "VENTURE_JIT_EXCLUSIVE_ELISION", "VENTURE_JIT_EXCLUSIVE_GENERATIONS", "VENTURE_JIT_FRAME_CHAIN",
                           "VENTURE_JIT_HOST_RETURNS", "VENTURE_JIT_INLINE_ATOMICS", "VENTURE_JIT_INLINE_DISPATCH", "VENTURE_JIT_INLINE_RSB_POP",
                           "VENTURE_JIT_LOCKED_EXCLUSIVE_LOADS", "VENTURE_JIT_LOOP_LINKS", "VENTURE_JIT_LOW_LANE_ALIAS", "VENTURE_JIT_NZCV_LIVENESS", "VENTURE_JIT_RECIP_ESTIMATE_CALL",
                           "VENTURE_JIT_REDUCED_ERROR_FP", "VENTURE_JIT_SITE_CACHE", "VENTURE_JIT_SVC_RETURN_LINK", "VENTURE_PROFILE_OUTLINED_ATOMICS"}) {
    const auto* value = environment::getenv(name);
    h = fnv(h, name);
    h = fnv(h, value ? std::string_view(value) : std::string_view("unset"));
  }
#if defined(__x86_64__) || defined(_M_X64)
  // A scan opt-out must also bypass saved grouped loops.
  if (const auto* scans = environment::getenv("VENTURE_JIT_SCAN_LOOPS"); scans && std::string_view(scans) == "0")
    h = fnv(h, "VENTURE_JIT_SCAN_LOOPS=0");
  unsigned regs[4]{};
  // The default return path also depends on the CPU vendor (leaf 0).
  for (const unsigned leaf : {0x0u, 0x1u, 0x7u, 0x80000001u}) {
    if (__get_cpuid_count(leaf, 0, &regs[0], &regs[1], &regs[2], &regs[3])) {
      regs[1] &= leaf == 1 ? 0x00ffffffu : ~0u;  // leaf 1 EBX: APIC ID and CPU count vary
      h = fnv(h, regs, sizeof(regs));
    }
  }
  // Identical CPUID leaves can have different OS-enabled vector state.
  // The diagnostic mask is already in the option list above.
  const auto features = jit_backend::portable::GetHostFeatures();
  h = fnv(h, &features, sizeof(features));
  // Explicitly disabling leaf calls must also disable previously folded blocks.
  if (const auto* leaves = environment::getenv("VENTURE_JIT_INLINE_LEAVES"); leaves && std::string_view(leaves) == "0")
    h = fnv(h, "VENTURE_JIT_INLINE_LEAVES=0");
  // Opt-in host returns also depend on the process shadow-stack policy.
  if (const auto* returns = environment::getenv("VENTURE_JIT_HOST_RETURNS"); returns && std::string_view(returns) == "1") {
    const bool shadow_stack = platform::user_shadow_stack_active();
    h = fnv(h, &shadow_stack, sizeof(shadow_stack));
  }
#endif
  return h;
}

std::FILE* open_file(const std::filesystem::path& file, const char* mode) {
#ifdef _WIN32
  const std::wstring wide(mode, mode + std::strlen(mode));
  return _wfopen(paths::io_path(file).c_str(), wide.c_str());
#else
  return std::fopen(paths::io_path(file).c_str(), mode);
#endif
}

// A read-only view of the first `size` bytes, kept for the process lifetime.
const std::uint8_t* map_file(const std::filesystem::path& file, std::uint64_t size) {
  if (!size) return nullptr;
#ifdef _WIN32
  HANDLE handle = CreateFileW(paths::io_path(file).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return nullptr;
  HANDLE mapping = CreateFileMappingW(handle, nullptr, PAGE_READONLY, DWORD(size >> 32), DWORD(size), nullptr);
  CloseHandle(handle);
  if (!mapping) return nullptr;
  void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, size);
  CloseHandle(mapping);
  return static_cast<const std::uint8_t*>(view);
#else
  const int fd = ::open(paths::io_path(file).c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return nullptr;
  void* view = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
  ::close(fd);
  return view == MAP_FAILED ? nullptr : static_cast<const std::uint8_t*>(view);
#endif
}

// A read-only view of [offset, offset + size), kept for the process lifetime: the
// records one batch appended, so installs read them without a lock or a file read.
const std::uint8_t* map_range(const std::filesystem::path& file, std::uint64_t offset, std::uint64_t size) {
  if (!size) return nullptr;
#ifdef _WIN32
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  const std::uint64_t base = offset / info.dwAllocationGranularity * info.dwAllocationGranularity, end = offset + size;
  HANDLE handle = CreateFileW(paths::io_path(file).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return nullptr;
  HANDLE mapping = CreateFileMappingW(handle, nullptr, PAGE_READONLY, DWORD(end >> 32), DWORD(end), nullptr);
  CloseHandle(handle);
  if (!mapping) return nullptr;
  void* view = MapViewOfFile(mapping, FILE_MAP_READ, DWORD(base >> 32), DWORD(base), SIZE_T(end - base));
  CloseHandle(mapping);
  return view ? static_cast<const std::uint8_t*>(view) + (offset - base) : nullptr;
#else
  const auto page = std::uint64_t(sysconf(_SC_PAGESIZE));
  const std::uint64_t base = offset / page * page;
  const int fd = ::open(paths::io_path(file).c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return nullptr;
  void* view = mmap(nullptr, offset + size - base, PROT_READ, MAP_PRIVATE, fd, off_t(base));
  ::close(fd);
  return view == MAP_FAILED ? nullptr : static_cast<const std::uint8_t*>(view) + (offset - base);
#endif
}

void unmap(const std::uint8_t* view, std::uint64_t size) {
#ifdef _WIN32
  (void)size;
  UnmapViewOfFile(view);
#else
  munmap(const_cast<std::uint8_t*>(view), size);
#endif
}

struct Header {
  std::uint64_t descriptor;
  std::uint32_t size;
  std::uint32_t check;
};
static_assert(sizeof(Header) == 16);

// VPC6 keeps one compact directory in front of each group of compressed
// blocks. Opening a large cache visits the directories and skips all the
// payloads. Each payload starts with its own four-byte check. This lets a
// later install read both the check and the compressed data in one place.
//
// [Header: directory byte count and check][entries + sentinel][payloads]
// Entries locate their payload relative to themselves. The next entry
// locates its end, including for the last block. A live writer can index an
// entry with one pointer. Reopening caches the payload offset and size in
// the same eight bytes so no second directory lookup is needed.
constexpr std::uint64_t kDirectoryDescriptor = ~2ull;
constexpr std::size_t kGroupEntries = 2048;
constexpr std::size_t kGroupData = 1 << 20;
struct DirectoryEntry {
  using Key = std::array<std::uint8_t, 8>;
  Key key; // byte array to avoid padding between entries
  std::uint32_t distance;
  std::uint64_t descriptor() const { return std::bit_cast<std::uint64_t>(key); }
};
static_assert(sizeof(DirectoryEntry) == 12);

struct Location {
  std::uint32_t offset, size;
};
static_assert(sizeof(Location) == 8 && kFileLimit <= (std::uint64_t{1} << 32));

DirectoryEntry read_entry(const std::uint8_t* record) {
  DirectoryEntry entry;
  std::memcpy(&entry, record, sizeof(entry));
  return entry;
}

// Check the entire directory before publishing any entry. A process killed
// during a write loses at most the incomplete final group on the next open.
std::size_t group_size(const std::uint8_t* directory, std::size_t available, const Header& h) {
  if (h.size > available || h.size < 2 * sizeof(DirectoryEntry) || h.size > (kGroupEntries + 1) * sizeof(DirectoryEntry) ||
      h.size % sizeof(DirectoryEntry) || check(directory, h.size) != h.check)
    return 0;
  if (read_entry(directory).distance != h.size) return 0;
  std::uint64_t end = h.size;
  for (std::size_t i = sizeof(DirectoryEntry); i < h.size; i += sizeof(DirectoryEntry)) {
    const auto next = i + std::uint64_t(read_entry(directory + i).distance);
    if (next > available || next <= end + 8 || next - end > 8 + LZ4_COMPRESSBOUND(kRecordLimit))
      return 0;
    end = next;
  }
  return static_cast<std::size_t>(end);
}

// The OS reader-writer lock: a shared acquire is one atomic operation (libc++'s
// std::shared_mutex takes a mutex for every reader).
class RwLock {
 public:
#ifdef _WIN32
  void lock() noexcept { AcquireSRWLockExclusive(&lock_); }
  void unlock() noexcept { ReleaseSRWLockExclusive(&lock_); }
  void lock_shared() noexcept { AcquireSRWLockShared(&lock_); }
  void unlock_shared() noexcept { ReleaseSRWLockShared(&lock_); }
 private:
  SRWLOCK lock_ = SRWLOCK_INIT;
#else
  ~RwLock() { pthread_rwlock_destroy(&lock_); }
  void lock() noexcept { pthread_rwlock_wrlock(&lock_); }
  void unlock() noexcept { pthread_rwlock_unlock(&lock_); }
  void lock_shared() noexcept { pthread_rwlock_rdlock(&lock_); }
  void unlock_shared() noexcept { pthread_rwlock_unlock(&lock_); }
 private:
  pthread_rwlock_t lock_ = PTHREAD_RWLOCK_INITIALIZER;
#endif
};

// Atomic hints for stores since open(). The shard lock serializes
// updates. Bits stay set from insertion through mapping, so a collision
// only costs a locked lookup. A read-only session allocates nothing.
struct StoreFilter {
  // The top six hash bits select the shard. The next ten select a
  // word, with two probes in that word. Each active shard uses 12 KiB.
  std::array<std::atomic<std::uint64_t>, 1024> words{};
  std::array<std::atomic<std::uint64_t>, 512> mapped{};

  static std::uint64_t mask(std::uint64_t hash) {
    return (std::uint64_t{1} << ((hash >> 42) & 63)) |
           (std::uint64_t{1} << ((hash >> 27) & 63));
  }
  bool possible(std::uint64_t hash) const {
    const auto wanted = mask(hash);
    return (words[(hash >> 48) & 1023].load(std::memory_order_acquire) & wanted) == wanted;
  }
  void publish(std::uint64_t hash) {
    auto& word = words[(hash >> 48) & 1023];
    word.store(word.load(std::memory_order_relaxed) | mask(hash), std::memory_order_release);
  }
  // Only successfully mapped keys qualify. The written index never
  // erases them. Zero is legal, so a zero tag cannot prove a hit.
  bool known_mapped(std::uint64_t hash, std::uint64_t key) const {
    return key && mapped[(hash >> 49) & 511].load(std::memory_order_acquire) == key;
  }
  void remember_mapped(std::uint64_t hash, std::uint64_t key) {
    mapped[(hash >> 49) & 511].store(key, std::memory_order_release);
  }
};

// Blocks stored this run, by descriptor. Every guest thread looks blocks up and
// stores them, the background translators more often still: each shard has its own lock.
struct alignas(64) Shard {
  RwLock lock;
  std::unique_ptr<StoreFilter> hints;
  std::atomic<const StoreFilter*> published{};
  // Stored, not yet taken by the writer; being written; written, in the views their batches mapped.
  std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> pending, in_flight;
  std::size_t pending_bytes = 0;
  boost::unordered_flat_map<std::uint64_t, const std::uint8_t*> index;
  // The newest copy first: a recompile (changed guest code) replaces a written block. Under the lock.
  const std::vector<std::uint8_t>* unwritten(std::uint64_t descriptor) const {
    if (const auto it = pending.find(descriptor); it != pending.end()) return &it->second;
    if (const auto it = in_flight.find(descriptor); it != in_flight.end()) return &it->second;
    return nullptr;
  }
};
constexpr std::size_t kShards = 64;
std::uint64_t record_hash(std::uint64_t descriptor) { return descriptor * 0x9e3779b97f4a7c15ull; }
std::size_t shard_of(std::uint64_t descriptor) { return record_hash(descriptor) >> 58; }
static_assert(kShards == 64);

} // namespace

struct PortableBlockCache::Impl {
  std::shared_ptr<Dynarmic::Backend::X64::SharedCode> shared_code;
  void report_sharing() const {
#if VENTURE_JIT_PORTABLE_BLOCKS
    if (!shared_code) return;
    const auto stats = shared_code->GetStats();
    if (stats.bodies)
      log::info("jit", "Shared {} code bodies, {} bytes committed. {} reuses of {} bytes",
                stats.bodies, stats.committed, stats.reuses, stats.reused_bytes);
#endif
  }
  std::filesystem::path file;
  // The writer's state (end, writing) and flush(); the blocks are in the shards.
  std::mutex mutex;
  std::FILE* writer = nullptr;
  std::unique_ptr<FileLock> lock;
  // Startup lookups stay lock-free. The index never grows after open().
  // A replacement clears the old location's size under the shard lock.
  // Zero is not a valid payload size. A racing reader may finish decoding
  // the old immutable mapping, which still undergoes guest-code validation.
  const std::uint8_t* view = nullptr;
  std::uint64_t view_size = 0;
  boost::unordered_flat_map<std::uint64_t, Location> loaded;
  Location startup(std::uint64_t descriptor) {
    if (!view) return {};
    auto it = loaded.find(descriptor);
    if (it == loaded.end()) return {};
    return {it->second.offset, std::atomic_ref(it->second.size).load(std::memory_order_acquire)};
  }
  // The file's last explored mark at startup: loaded records before it, bar its exceptions, are explored.
  std::uint64_t explored_end = 0;
  boost::unordered_flat_set<std::uint64_t> explored_exceptions;
  // Descriptors of records no mark covers yet (the writer's, under the mutex): loaded ones past
  // the last mark, the mark's exceptions, and every record written since.
  std::vector<std::uint64_t> unmarked;
  std::array<Shard, kShards> shards;
  Shard& shard(std::uint64_t descriptor) { return shards[shard_of(descriptor)]; }
  std::uint64_t end = 0;
  std::atomic<std::uint64_t> end_published{0};  // end, for readers without the mutex
  std::condition_variable changed;
  bool writing = false;
  bool write_failed = false;  // a write to the file failed; only the batch being written uses it
  // Readers and background translators update these on every lookup.
  // Keep independent workers off one another's cache lines and fold at
  // report time. Atomic updates also cover collisions after thread churn.
  struct alignas(64) Counts {
    std::atomic<std::uint64_t> hits{}, misses{}, stores{};
  };
  std::array<Counts, 64> counts{};
  static unsigned worker_index() noexcept {
    static std::atomic<unsigned> next{};
    thread_local const auto slot = next.fetch_add(1, std::memory_order_relaxed);
    return slot;
  }
  Counts& local_counts() noexcept { return counts[worker_index() % counts.size()]; }
  std::atomic<std::uint64_t> verified{0}, mismatched{0}, benign{0};
  // Raw bytes of the records in pending and in_flight, and stores dropped past kUnwrittenLimit.
  detail::CacheBacklog backlog;
  std::atomic<std::uint64_t> dropped{0};
  // Verify mode: every stored block is translated again and compared.
  bool verify = false;
  std::mutex verify_mutex;
  std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> verify_expected;  // found, not yet translated again
  bool take_verify_expected(std::uint64_t descriptor, std::vector<std::uint8_t>& out) noexcept {
    std::lock_guard lock(verify_mutex);
    const auto it = verify_expected.find(descriptor);
    if (it == verify_expected.end()) return false;
    out = std::move(it->second);
    verify_expected.erase(it);
    return true;
  }
  void verify_block(std::uint64_t descriptor, const std::vector<std::uint8_t>& expected, const std::uint8_t* data, std::size_t size) {
#if VENTURE_JIT_PORTABLE_BLOCKS
    const auto difference = jit_backend::portable::ComparePortableBlocks(expected, {data, size});
#else
    const std::string difference = expected.size() == size && std::memcmp(expected.data(), data, size) == 0 ? "" : "bytes differ";
#endif
    verified.fetch_add(1, std::memory_order_relaxed);
    if (difference.starts_with('~') || difference == "guest ranges differ") {
      benign.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    if (!difference.empty() && mismatched.fetch_add(1, std::memory_order_relaxed) < 200)
      log::warn("jit", "Portable block {:#x} differs: {}", descriptor, difference);
  }
  std::uint32_t exclude = 0;
  std::uint64_t svc_mask = 0, svc_value = 0, mask = 0, value = 0;
  std::atomic<std::uint64_t> svc_installed{0};
  // Put small records immediately after the dictionary.
  // LZ4 recognizes a contiguous prefix and avoids the external dictionary
  // path for each match. Keep the prefix immutable and the output bounded.
  static constexpr std::size_t kPrefixOutput = 16 * 1024;
  struct alignas(64) Prefix {
    std::atomic_flag busy{};
    bool ready = false;
    std::array<std::uint8_t, kDictionarySize + kPrefixOutput> bytes;
  };
  mutable std::array<Prefix, 4> prefixes;
  std::span<const std::uint8_t> dictionary;
  bool has_dictionary = false;

  // Called once, before the first record that uses this dictionary is published.
  void set_dictionary(std::span<const std::uint8_t> bytes) {
    auto& first = prefixes.front();
    std::copy(bytes.begin(), bytes.end(), first.bytes.begin());
    first.ready = true;
    dictionary = {first.bytes.data(), bytes.size()};
    has_dictionary = true;
  }

  LZ4_stream_t dictionary_stream, record_stream;
  bool streams_ready = false;

  // A stored record ([u32 size][LZ4 data]) into `out`; false if it does not decode.
  bool decompress(const std::uint8_t* stored, std::size_t size, std::vector<std::uint8_t>& out) const {
    std::uint32_t raw;
    if (size < sizeof(raw)) return false;
    std::memcpy(&raw, stored, sizeof(raw));
    if (raw > kRecordLimit) return false;
    const auto unpack = [&](std::uint8_t* dst, const std::uint8_t* dict, std::size_t capacity) {
      return LZ4_decompress_safe_usingDict(reinterpret_cast<const char*>(stored + sizeof(raw)),
          reinterpret_cast<char*>(dst), int(size - sizeof(raw)), int(capacity),
          reinterpret_cast<const char*>(dict), int(dictionary.size())) == int(raw);
    };
    // Limit scratch space independently of guest thread count. Reuse a
    // worker's preferred slot and copy the dictionary on first use only.
    // The slot stays with the cache, including during a guest TLS destructor.
    if (raw <= kPrefixOutput && !dictionary.empty()) {
      auto& slot = prefixes[worker_index() % prefixes.size()];
      if (!slot.busy.test(std::memory_order_relaxed) && !slot.busy.test_and_set(std::memory_order_acquire)) {
        struct Release {
          std::atomic_flag& flag;
          ~Release() { flag.clear(std::memory_order_release); }
        } release{slot.busy};
        if (!slot.ready) {
          std::copy(dictionary.begin(), dictionary.end(), slot.bytes.begin());
          slot.ready = true;
        }
        auto* const dst = slot.bytes.data() + dictionary.size();
        // Supply the whole bounded buffer so LZ4 can use its fast loop
        // through the end of a small record. Still require the exact size.
        if (!unpack(dst, slot.bytes.data(), kPrefixOutput)) return false;
        out.assign(dst, dst + raw);
        return true;
      }
    }
    // A slot collision never blocks a guest thread.
    out.resize(raw);
    return unpack(out.data(), dictionary.data(), raw);
  }

  bool decode(const std::uint8_t* data, std::size_t size, std::vector<std::uint8_t>& out) const {
    if (size <= 8 || size > 8 + LZ4_COMPRESSBOUND(kRecordLimit)) return false;
    std::uint32_t expected;
    std::memcpy(&expected, data, sizeof(expected));
    data += sizeof(expected);
    size -= sizeof(expected);
    return check(data, size) == expected && decompress(data, size, out);
  }

  bool decode_written(const std::uint8_t* record, std::uint64_t descriptor, std::vector<std::uint8_t>& out) const {
    const auto entry = read_entry(record);
    const auto next = read_entry(record + sizeof(DirectoryEntry));
    return entry.descriptor() == descriptor &&
           decode(record + entry.distance, sizeof(DirectoryEntry) + next.distance - entry.distance, out);
  }

  // Compress a record against the read-only dictionary. Each encoder
  // owns its stream and enough room for the largest possible output.
  static std::size_t bound(std::size_t size) {
    return sizeof(std::uint32_t) + std::size_t(LZ4_compressBound(int(size)));
  }

  std::uint32_t compress(LZ4_stream_t* stream, const std::vector<std::uint8_t>& raw, std::uint8_t* out) const {
    const auto size = std::uint32_t(raw.size());
    std::memcpy(out, &size, sizeof(size));
    LZ4_resetStream_fast(stream);
    LZ4_attach_dictionary(stream, &dictionary_stream);
    const int n = LZ4_compress_fast_continue(stream, reinterpret_cast<const char*>(raw.data()),
        reinterpret_cast<char*>(out + sizeof(size)), int(size), LZ4_compressBound(int(size)), 1);
    return sizeof(size) + std::uint32_t(n > 0 ? n : 0);
  }

  // One slot for the next shard while the writer processes this one.
  // The worker only reads immutable in-flight blocks. The writer retains
  // all group, file and publication decisions, including the order.
  struct Encoder {
    static constexpr std::size_t kCapacity = 4u << 20;
    struct Record { std::uint64_t key; std::uint32_t size, checksum; };
    std::array<std::uint8_t, kCapacity> output;
    std::array<Record, 8192> records;
    std::binary_semaphore request{0}, ready{0};
    const Shard* input = nullptr;
    bool complete = false;
    std::thread worker;

    explicit Encoder(const Impl& cache) : worker([this, &cache] {
      platform::lower_worker_thread_priority();
      LZ4_stream_t stream;
      LZ4_initStream(&stream, sizeof(stream));
      for (;;) {
        request.acquire();
        if (!input) return;
        std::size_t offset = 0, count = 0;
        for (const auto& [key, raw] : input->in_flight) {
          if (bound(raw.size()) > output.size() - offset) break;
          auto* out = output.data() + offset;
          const auto size = cache.compress(&stream, raw, out);
          records[count++] = {key, size, check(out, size)};
          offset += size;
        }
        complete = count == input->in_flight.size();
        ready.release();
      }
    }) {}

    void start(const Shard& shard) {
      if (shard.in_flight.empty() || shard.in_flight.size() > records.size()) return;
      input = &shard;
      request.release();
    }
    bool take() {
      if (!input) return false;
      ready.acquire();
      input = nullptr;
      return complete;
    }
    ~Encoder() {
      // Also join on a short write or a full cache before releasing the batch.
      take();
      request.release();
      worker.join();
    }
  };

  void open() {
    const auto directory = file.parent_path();
    std::filesystem::create_directories(directory);
    try {
      lock = std::make_unique<FileLock>(directory / "ptc.lock", false);
    } catch (...) {
      // Another process for this game owns the file: read-only.
    }
    if (lock) {
      // Files of other builds or options never match again.
      for (const auto& e : std::filesystem::directory_iterator(directory)) {
        std::error_code ignored;
        if (e.path().extension() == ".vpc" && e.path() != file) std::filesystem::remove(e.path(), ignored);
      }
    }
    if (lock && !environment::getenv("VENTURE_JIT_PTC_DIR"))
      trim_other_titles(kTotalLimit - std::min(kTotalLimit, kFileLimit));
    std::uint64_t good = 0;
    std::error_code error;
    const auto size = std::filesystem::exists(file, error) ? std::filesystem::file_size(file, error) : 0;
    if (const auto* bytes = size >= 4 ? map_file(file, size) : nullptr) {
      if (!std::memcmp(bytes, kMagic, 4)) {
        good = 4;
        std::vector<std::pair<std::uint64_t, std::uint32_t>> directories;
        std::size_t records = 0;
        Header h;
#ifdef __linux__
        // Directory reads are spaced too far apart for sequential kernel
        // readahead on a cold file. Hint one window ahead while scanning,
        // instead of faulting in every group then stalling on early installs.
        constexpr std::uint64_t window = 4 << 20;
        std::uint64_t requested = 0;
#endif
        while (good + sizeof(h) <= size) {
#ifdef __linux__
          while (requested < size && requested < good + window) {
            madvise(const_cast<std::uint8_t*>(bytes) + requested, std::min<std::uint64_t>(window, size - requested), MADV_WILLNEED);
            requested += window;
          }
#endif
          std::memcpy(&h, bytes + good, sizeof(h));
          const auto body = good + sizeof(h);
          if (h.size > kRecordLimit || body + h.size > size) break;
          if (good == 4) {
            if (h.descriptor != kDictionaryDescriptor || h.size > kDictionarySize || check(bytes + body, h.size) != h.check) break;
            set_dictionary({bytes + body, h.size});
          } else if (h.descriptor == kExploredDescriptor) {
            if (h.size % 8 == 0 && check(bytes + body, h.size) == h.check) {
              explored_end = good;
              explored_exceptions.clear();
              for (std::uint32_t i = 0; i < h.size; i += 8) {
                std::uint64_t d;
                std::memcpy(&d, bytes + body + i, 8);
                explored_exceptions.insert(d);
              }
            }
          } else if (h.descriptor == kDirectoryDescriptor) {
            const auto group = group_size(bytes + body, size - body, h);
            if (!group || body + group > kFileLimit) break;
            const auto count = h.size / sizeof(DirectoryEntry) - 1;
            directories.emplace_back(body, count);
            records += count;
            good = body + group;
            continue;
          } else {
            break;
          }
          good = body + h.size;
        }
        // Visit the newest entry for each descriptor first, including
        // replacements within a group. Its exploration status is final,
        // so no second walk of the entire hash table is needed.
        loaded.reserve(records);
        if (lock && !explored_end) unmarked.reserve(records);
        for (auto it = directories.rbegin(); it != directories.rend(); ++it) {
          const auto [at, count] = *it;
          auto next = read_entry(bytes + at + count * sizeof(DirectoryEntry));
          for (std::uint32_t i = count; i > 0; --i) {
            const auto offset = at + (i - 1) * sizeof(DirectoryEntry);
            const auto entry = read_entry(bytes + offset);
            const auto key = entry.descriptor();
            const Location location{std::uint32_t(offset + entry.distance),
                                    std::uint32_t(sizeof(DirectoryEntry) + next.distance - entry.distance)};
            if (loaded.try_emplace(key, location).second && lock &&
                (location.offset >= explored_end || (!explored_exceptions.empty() && explored_exceptions.contains(key))))
              unmarked.push_back(key);
            next = entry;
          }
        }
      }
      if (good) {
        view = bytes;
        view_size = good;
      } else {
        // Another format: the file is rewritten below, and a mapped file cannot be truncated.
        unmap(bytes, size);
      }
    }
    if (lock) {
      if (good == 0) {
        std::FILE* f = open_file(file, "wb");
        if (!f) return;
        std::fwrite(kMagic, 1, 4, f);
        std::fclose(f);
        good = 4;
      } else if (size != good) {
        // A torn tail from a killed process. The view must go first: a mapped file cannot shrink.
        unmap(view, size);
        error.clear();
        std::filesystem::resize_file(file, good, error);
        view = map_file(file, good);
        if (!view) loaded.clear();
        if (error) {
          // Still mapped elsewhere (a previous run not yet gone): appended records would land
          // after the torn bytes, not at `good` where they are indexed. Read-only this run.
          log::warn("jit", "Portable block cache: cannot cut a torn tail ({}); not writing this run", error.message());
          lock.reset();
        }
      }
      if (lock) writer = open_file(file, "ab");
    }
    end = good;
    end_published.store(end);
    if (!writer || !view) unmarked.clear();
    log::info("jit", "Portable block cache: {} blocks ({} MB) in {}, {} explored", loaded.size(), end >> 20, paths::utf8(file.filename()),
              explored_end ? loaded.size() - std::min(loaded.size(), unmarked.size()) : 0);
    if (view && view_size) {
      // Read the file ahead off the guest threads, so an install never waits on the disk. Only into
      // the OS file cache: the pages join this process's working set when an install reads them,
      // most records are never installed in a run, and the file is gigabytes for big titles.
      std::thread([bytes = view, size = view_size] {
#ifdef _WIN32
        WIN32_MEMORY_RANGE_ENTRY range{const_cast<std::uint8_t*>(bytes), SIZE_T(size)};
        PrefetchVirtualMemory(GetCurrentProcess(), 1, &range, 0);
#else
        // In small steps: Linux reads no more than the device's read-ahead or request size per call
        // (a few hundred KB) and drops the rest without an error, so one call leaves the file on the disk.
        constexpr std::uint64_t step = 128 * 1024;
        for (std::uint64_t at = 0; at < size; at += step)
          madvise(const_cast<std::uint8_t*>(bytes) + at, std::min<std::uint64_t>(step, size - at), MADV_WILLNEED);
#endif
      }).detach();
    }
    if (writer) std::thread([this] { run(); }).detach();
  }

  // Least recently written first, other titles' caches go until the rest fit in
  // `budget`. A cache in use (its lock held) is never removed.
  void trim_other_titles(std::uint64_t budget) noexcept {
    try {
      struct Entry { std::filesystem::path file; std::uintmax_t size; std::filesystem::file_time_type time; };
      std::vector<Entry> entries;
      std::uint64_t total = 0;
      std::error_code error;
      const auto& config = process_config();
      if (config.cache_dir.filename() != game_cache::runtime) return;
      for (const auto& cache : game_cache::other_caches(config.cache_dir.parent_path(), config.package)) {
        const auto blocks = cache / game_cache::runtime / "jit-blocks";
        if (is_link(blocks.parent_path()) || !std::filesystem::is_directory(blocks, error) || is_link(blocks)) continue;
        for (const auto& e : std::filesystem::directory_iterator(blocks, error)) {
          if (e.path().extension() != ".vpc" || is_link(e.path()) || !e.is_regular_file(error)) continue;
          const auto size = e.file_size(error);
          if (error) continue;
          entries.push_back({e.path(), size, e.last_write_time(error)});
          total += size;
        }
      }
      if (total <= budget) return;
      std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.time < b.time; });
      for (const auto& e : entries) {
        if (total <= budget) break;
        std::unique_ptr<FileLock> other;
        try { other = std::make_unique<FileLock>(e.file.parent_path() / "ptc.lock", false); } catch (...) { continue; }
        if (std::filesystem::remove(e.file, error)) {
          total -= e.size;
          log::info("jit", "Portable block cache: removed {} MB of another title's blocks (all titles over {} GB)", e.size >> 20, kTotalLimit >> 30);
        }
      }
    } catch (...) {}
  }

  static long long _ftelli64_or(std::FILE* f) {
#ifdef _WIN32
    return _ftelli64(f);
#else
    return ftello(f);
#endif
  }

  // One batch at a time: flush() and the background writer both call this, and a batch
  // uses in_flight, the file position, the dictionary and the compression streams
  // without other locks. A second batch would replace in_flight under the first one
  // and free its buffers while the first still reads and then frees them.
  void write_pending(std::unique_lock<std::mutex>& held) {
    if (!writer) return;
    changed.wait(held, [&] { return !writing; });
    writing = true;
    const auto base = end;
    held.unlock();
    // Each batch stays visible to lookups (in_flight) until its records are indexed.
    // Only this thread changes in_flight, so it reads them without the lock.
    std::uint64_t batch_bytes = 0;
    bool any = false;
    for (auto& shard : shards) {
      std::unique_lock lock(shard.lock);
      shard.in_flight = std::move(shard.pending);
      shard.pending.clear();
      batch_bytes += std::exchange(shard.pending_bytes, 0);
      any = any || !shard.in_flight.empty();
    }
    std::uint64_t offset = base;
    std::array<std::vector<std::pair<std::uint64_t, std::uint64_t>>, kShards> written;
    // After a failed write the file holds bytes past `end` that no record accounts for:
    // a later batch's offsets would no longer match the file, so nothing more is written.
    const bool writable = any && !write_failed;
    if (writable && !has_dictionary && offset == sizeof(kMagic)) {
      // A new file: its first blocks become the dictionary every record is compressed against.
      std::vector<std::uint8_t> sample;
      for (std::size_t i = 0; i < kShards && sample.size() < kDictionarySize; ++i)
        for (const auto& [descriptor, bytes] : shards[i].in_flight) {
          sample.insert(sample.end(), bytes.begin(), bytes.begin() + std::ptrdiff_t(std::min(bytes.size(), kDictionarySize - sample.size())));
          if (sample.size() >= kDictionarySize) break;
        }
      const Header h{kDictionaryDescriptor, std::uint32_t(sample.size()), check(sample.data(), sample.size())};
      if (std::fwrite(&h, sizeof(h), 1, writer) == 1 && std::fwrite(sample.data(), 1, sample.size(), writer) == sample.size()) {
        set_dictionary(sample);
        offset += sizeof(h) + dictionary.size();
      } else {
        write_failed = true;
      }
    }
    if (writable && has_dictionary && !write_failed) {
      std::vector<std::uint8_t> stored, data;
      std::vector<DirectoryEntry> entries;
      const auto finish_group = [&] {
        if (entries.empty()) return true;
        // Stored offsets initially refer to the start of the data. Convert
        // them to distances from the individual entries, including the end.
        entries.push_back({{}, std::uint32_t(data.size())});
        const auto size = std::uint32_t(entries.size() * sizeof(DirectoryEntry));
        for (std::size_t i = 0; i < entries.size(); ++i)
          entries[i].distance += std::uint32_t(size - i * sizeof(DirectoryEntry));
        const Header h{kDirectoryDescriptor, size, check(reinterpret_cast<const std::uint8_t*>(entries.data()), size)};
        if (std::fwrite(&h, sizeof(h), 1, writer) != 1 || std::fwrite(entries.data(), 1, size, writer) != size ||
            std::fwrite(data.data(), 1, data.size(), writer) != data.size()) {
          write_failed = true;
          return false;
        }
        offset += sizeof(h);
        for (std::size_t i = 0; i + 1 < entries.size(); ++i) {
          const auto d = entries[i].descriptor();
          written[shard_of(d)].emplace_back(d, offset + i * sizeof(DirectoryEntry));
        }
        offset += size + data.size();
        entries.clear();
        data.clear();
        return true;
      };
      const auto append = [&](std::uint64_t descriptor, const std::uint8_t* bytes, std::size_t size, std::uint32_t checksum) {
        if (entries.size() == kGroupEntries || data.size() + sizeof(checksum) + size > kGroupData) {
          if (!finish_group()) return false;
        }
        const auto total = sizeof(Header) + (entries.size() + 2) * sizeof(DirectoryEntry)
                         + data.size() + sizeof(checksum) + size;
        if (size <= sizeof(std::uint32_t) || offset + total > kFileLimit) return false;
        entries.push_back({std::bit_cast<DirectoryEntry::Key>(descriptor), std::uint32_t(data.size())});
        const auto at = data.size();
        data.resize(at + sizeof(checksum) + size);
        std::memcpy(data.data() + at, &checksum, sizeof(checksum));
        std::memcpy(data.data() + at + sizeof(checksum), bytes, size);
        return true;
      };
      if (!streams_ready) {
        LZ4_initStream(&dictionary_stream, sizeof(dictionary_stream));
        LZ4_initStream(&record_stream, sizeof(record_stream));
        LZ4_loadDict(&dictionary_stream, reinterpret_cast<const char*>(dictionary.data()), int(dictionary.size()));
        streams_ready = true;
      }
      // Amortize one lower-priority worker over a large flush. The two
      // streams share only the read-only dictionary loaded above.
      std::unique_ptr<Encoder> helper;
      if (batch_bytes >= (8u << 20) && platform::usable_cpu_count() >= 4) {
        try { helper = std::make_unique<Encoder>(*this); }
        catch (...) {}  // The writer can always run alone.
      }
      bool full = false;
      static_assert(kShards % 2 == 0);
      for (std::size_t i = 0; i < kShards && !full; ++i) {
        // While writing an even shard, encode its odd neighbor. A
        // skipped or oversized shard just takes the ordinary path.
        if (helper && !(i & 1)) helper->start(shards[i + 1]);
        const auto& batch = shards[i].in_flight;
        if (helper && (i & 1) && helper->take()) {
          const auto* bytes = helper->output.data();
          for (std::size_t j = 0; j < batch.size(); ++j) {
            const auto& record = helper->records[j];
            if (!append(record.key, bytes, record.size, record.checksum)) {
              full = true;
              break;
            }
            bytes += record.size;
          }
          continue;
        }
        for (const auto& [descriptor, bytes] : batch) {
          stored.resize(bound(bytes.size()));
          const auto size = compress(&record_stream, bytes, stored.data());
          if (!append(descriptor, stored.data(), size, check(stored.data(), size))) {
            full = true;
            break;
          }
        }
      }
      if (!write_failed) finish_group();
    }
    if (writable && std::fflush(writer) != 0) {
      // Do not map a range the OS could not write.
      write_failed = true;
      offset = base;
      for (auto& batch : written) batch.clear();
    }
    // Unmapped records (no view) are translated again when they are next needed.
    // The records were just written, so their pages are in the OS file cache: an install reads
    // them without the disk, and only the pages installs read join the working set.
    const auto* view = offset > base ? map_range(file, base, offset - base) : nullptr;
    if (any) {
      for (std::size_t i = 0; i < kShards; ++i) {
        // The batch's buffers are freed after the lock is released: freeing thousands of
        // them under it stalled lookups on the shard for milliseconds.
        std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> done;
        std::unique_lock lock(shards[i].lock);
        if (view) {
          auto& index = shards[i].index;
          // Grow once for the first batch. Later batches can be entirely
          // replacements, so don't reserve their full size again.
          if (index.empty() && !written[i].empty()) index.reserve(written[i].size());
          for (const auto& [descriptor, at] : written[i]) {
            index.insert_or_assign(descriptor, view + (at - base));
            shards[i].hints->remember_mapped(record_hash(descriptor), descriptor);
          }
        }
        done.swap(shards[i].in_flight);
      }
    }
    backlog.replace(batch_bytes, 0);
    held.lock();
    for (const auto& batch : written)
      for (const auto& [descriptor, at] : batch) unmarked.push_back(descriptor);
    end = offset;
    // A failed file takes no more stores (store() and accepting() read this).
    end_published.store(write_failed ? std::max(end, kFileLimit) : end, std::memory_order_relaxed);
    writing = false;
    changed.notify_all();
  }

  // Appends a mark at the end of the file: every record before it is explored, bar the
  // unmarked ones `explored` rejects. False if nothing was new or the file takes no writes.
  bool mark_explored(const std::function<bool(std::uint64_t)>& explored) {
    std::unique_lock held(mutex);
    if (!writer) return false;
    changed.wait(held, [&] { return !writing; });
    if (write_failed || end + sizeof(Header) >= kFileLimit) return false;
    std::vector<std::uint64_t> exceptions;
    std::sort(unmarked.begin(), unmarked.end());
    unmarked.erase(std::unique(unmarked.begin(), unmarked.end()), unmarked.end());
    for (const auto d : unmarked)
      if (!explored(d)) exceptions.push_back(d);
    // No record became explored since the last mark: a new one would cover nothing more.
    if (exceptions.size() == unmarked.size()) return false;
    if (exceptions.size() * 8 > kRecordLimit || end + sizeof(Header) + exceptions.size() * 8 > kFileLimit) return false;
    const Header h{kExploredDescriptor, std::uint32_t(exceptions.size() * 8),
                   check(reinterpret_cast<const std::uint8_t*>(exceptions.data()), exceptions.size() * 8)};
    if (std::fwrite(&h, sizeof(h), 1, writer) != 1 ||
        std::fwrite(exceptions.data(), 8, exceptions.size(), writer) != exceptions.size() || std::fflush(writer) != 0) {
      write_failed = true;
      end_published.store(std::max(end, kFileLimit), std::memory_order_relaxed);
      return false;
    }
    end += sizeof(h) + h.size;
    end_published.store(end, std::memory_order_relaxed);
    log::info("jit", "Portable block cache: explored through {} MB; {} of {} new records not yet", end >> 20, exceptions.size(), unmarked.size());
    unmarked = std::move(exceptions);
    return true;
  }

  void run() {
    auto reported = std::chrono::steady_clock::now();
    std::uint64_t last = 0;
    for (;;) {
      // Batches back to back while a quarter of the unwritten limit or more waits.
      backlog.wait_for_batch();
      std::unique_lock held(mutex);
      write_pending(held);
      if (const auto now = std::chrono::steady_clock::now(); now - reported > std::chrono::seconds(10)) {
        reported = now;
        std::uint64_t h = 0, m = 0, s = 0;
        for (const auto& c : counts) {
          h += c.hits.load(std::memory_order_relaxed);
          m += c.misses.load(std::memory_order_relaxed);
          s += c.stores.load(std::memory_order_relaxed);
        }
        if (h + m + s != last) {
          last = h + m + s;
          log::info("jit", "Portable block cache: {} found, {} missed, {} stored, {} MB, {} verified, {} differ, {} benign; {}", h, m, s, end >> 20, verified.load(),
                    mismatched.load(), benign.load(), stats_report());
          report_sharing();
          // Memory its indexes and unwritten records hold (flat maps: bucket_count 16-byte slots).
          std::uint64_t index_bytes = loaded.bucket_count() * 16 +
                                      explored_exceptions.bucket_count() * 8 + unmarked.capacity() * 8;
          std::uint64_t unwritten_held = 0;
          std::size_t records = 0;
          for (auto& shard : shards) {
            std::shared_lock lock(shard.lock);
            index_bytes += shard.index.bucket_count() * 16;
            if (shard.hints) index_bytes += sizeof(StoreFilter);
            for (const auto* map : {&shard.pending, &shard.in_flight}) {
              records += map->size();
              unwritten_held += map->bucket_count() * 8;
              for (const auto& entry : *map) unwritten_held += entry.second.capacity() + 48;
            }
          }
          log::info("jit", "Portable block cache memory: indexes {} MiB, {} unwritten records {} MiB, {} dropped at the limit", index_bytes >> 20,
                    records, unwritten_held >> 20, dropped.load());
          if (svc_mask) log::info("jit", "bisect: {} HLE-call blocks installed", svc_installed.load());
        }
      }
    }
  }
};

PortableBlockCache* PortableBlockCache::get() {
  static PortableBlockCache* instance = []() -> PortableBlockCache* {
    // A backend without a portable block format translates every block when first reached.
    if (!VENTURE_JIT_PORTABLE_BLOCKS) return nullptr;
    // On by default; VENTURE_JIT_PTC=0 (Settings > Runtime > Keep translated code off) disables it.
    const auto* e = environment::getenv("VENTURE_JIT_PTC");
    if (e && std::string_view(e) == "0") return nullptr;
    try {
      // No cache directory (tests, tools): no cache, never one relative to the working directory.
      const auto& cache = process_config().cache_dir;
      auto directory = cache.empty() ? cache : cache / "jit-blocks";
      if (const auto* override_dir = environment::getenv("VENTURE_JIT_PTC_DIR")) directory = paths::from_utf8(override_dir);
      if (directory.empty()) return nullptr;
      char name[32];
      std::snprintf(name, sizeof(name), "%016llx.vpc", static_cast<unsigned long long>(fingerprint()));
      auto* impl = new Impl;
#if VENTURE_JIT_PORTABLE_BLOCKS
      if (const auto* opt = environment::getenv("VENTURE_JIT_SHARE_CODE"); !opt || std::string_view(opt) != "0") {
        try {
          impl->shared_code = std::make_shared<jit_backend::portable::SharedCode>();
        } catch (const std::bad_alloc&) {
          // Private portable installs remain available even without a pool.
        }
      }
#endif
      impl->file = directory / name;
      if (const auto* verify = environment::getenv("VENTURE_JIT_PTC_VERIFY")) impl->verify = std::string_view(verify) == "1";
      if (const auto* exclude = environment::getenv("VENTURE_JIT_PTC_EXCLUDE")) impl->exclude = std::uint32_t(std::strtoul(exclude, nullptr, 0));
      if (const auto* mask = environment::getenv("VENTURE_JIT_PTC_SVC_MASK")) impl->svc_mask = std::strtoull(mask, nullptr, 0);
      if (const auto* value = environment::getenv("VENTURE_JIT_PTC_SVC_VALUE")) impl->svc_value = std::strtoull(value, nullptr, 0);
      if (const auto* mask = environment::getenv("VENTURE_JIT_PTC_MASK")) impl->mask = std::strtoull(mask, nullptr, 0);
      if (const auto* value = environment::getenv("VENTURE_JIT_PTC_VALUE")) impl->value = std::strtoull(value, nullptr, 0);
      impl->open();
      if (!impl->view && !impl->writer) return nullptr;
      return new PortableBlockCache(impl);
    } catch (const std::exception& error) {
      log::warn("jit", "Portable block cache disabled: {}", error.what());
      return nullptr;
    }
  }();
  return instance;
}

std::shared_ptr<Dynarmic::Backend::X64::SharedCode> PortableBlockCache::shared_code() const noexcept {
  return impl_->shared_code;
}

void PortableBlockCache::store(std::uint64_t descriptor, const std::uint8_t* data, std::size_t size) noexcept {
  if (impl_->verify) [[unlikely]] {
    if (std::vector<std::uint8_t> expected; impl_->take_verify_expected(descriptor, expected)) {
      try { impl_->verify_block(descriptor, expected, data, size); } catch (...) {}
      return;
    }
  }
  if (!impl_->writer || size > kRecordLimit) return;
  try {
    if (impl_->end_published.load(std::memory_order_relaxed) >= kFileLimit) return;
    // A first launch's background translation outran the writer by 2.3M records (934 MiB
    // at 13 s in AC Nexus): past the limit the record is dropped instead of held.
    const auto before = impl_->backlog.bytes();
    if (before + size > kUnwrittenLimit) {
      impl_->dropped.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    std::vector<std::uint8_t> bytes(data, data + size);
    auto& shard = impl_->shard(descriptor);
    {
      std::unique_lock lock(shard.lock);
      if (!shard.hints) {
        shard.hints = std::make_unique<StoreFilter>();
        shard.published.store(shard.hints.get(), std::memory_order_release);
      }
      // A recompile of a stored block (its guest code changed) replaces it.
      auto [it, inserted] = shard.pending.try_emplace(descriptor, std::move(bytes));
      // Free a replaced record outside the lock.
      if (!inserted) it->second.swap(bytes);
      const std::size_t replaced = inserted ? 0 : bytes.size();
      if (inserted) {
        // Publish before hiding the startup entry. A reader that sees
        // the cleared size must also see the replacement's bits.
        shard.hints->publish(record_hash(descriptor));
        if (impl_->view) {
          auto old = impl_->loaded.find(descriptor);
          if (old != impl_->loaded.end())
            std::atomic_ref(old->second.size).store(0, std::memory_order_release);
        }
      }
      shard.pending_bytes = shard.pending_bytes - replaced + size;
      impl_->backlog.replace(replaced, size);
    }
    impl_->local_counts().stores.fetch_add(1, std::memory_order_relaxed);
  } catch (...) {}
}

std::pair<const std::uint8_t*, std::size_t> PortableBlockCache::find(std::uint64_t descriptor, std::vector<std::uint8_t>& buffer) noexcept {
  try {
    if (!copy(descriptor, buffer) || !buffer.data()) {
      impl_->local_counts().misses.fetch_add(1, std::memory_order_relaxed);
      return {nullptr, 0};
    }
    const auto* data = buffer.data();
    const auto size = buffer.size();
    const std::span<const std::uint8_t> bytes{data, size};
#if VENTURE_JIT_PORTABLE_BLOCKS
    namespace portable = jit_backend::portable;
    if (impl_->exclude) {
      // Diagnostics: refuse blocks with any reference kind in the mask (bit 16: fastmem sites, 17: links).
      const auto block = portable::DeserializePortableBlock(bytes);
      if (!block) return {nullptr, 0};
      std::uint32_t kinds = (block->fastmem.empty() ? 0 : 1u << 16) | (block->links.empty() ? 0 : 1u << 17);
      for (const auto& r : block->relocs) kinds |= 1u << unsigned(r.target.kind);
      if (kinds & impl_->exclude) return {nullptr, 0};
    }
    if (impl_->mask) {
      // Diagnostics: install only the blocks whose descriptor hash matches (value bit 63: all others).
      std::uint64_t h = descriptor * 0x9e3779b97f4a7c15ull;
      h ^= h >> 31;
      const bool invert = impl_->value >> 63, match = (h & impl_->mask) == (impl_->value & impl_->mask);
      if (match == invert) return {nullptr, 0};
      if (impl_->mask >= 0x3fff && match) {
        DlInfo info;
        const auto pc = descriptor & 0x00ffffffffffffffull;
        Linker::get().try_address_info(pc, &info);
        log::info("jit", "bisect match {:#x} {}+{:#x} {}+{:#x}", descriptor, info.path, pc - info.base, info.symbol, pc - info.symbol_address);
      }
    }
    if (impl_->svc_mask) {
      // Diagnostics: of the blocks with HLE calls, install only those whose hash matches.
      const auto block = portable::DeserializePortableBlock(bytes);
      if (!block) return {nullptr, 0};
      if (std::any_of(block->relocs.begin(), block->relocs.end(), [](const auto& r) { return r.target.kind == portable::PortableRefKind::Svc; })) {
        std::uint64_t h = descriptor * 0x9e3779b97f4a7c15ull;
        h ^= h >> 31;
        if ((h & impl_->svc_mask) != impl_->svc_value) return {nullptr, 0};
        impl_->svc_installed.fetch_add(1, std::memory_order_relaxed);
        if (impl_->svc_mask >= 0x3fff) log::info("jit", "bisect install {:#x}", descriptor);
      }
    }
#endif
    impl_->local_counts().hits.fetch_add(1, std::memory_order_relaxed);
    if (impl_->verify) {
      // The translation that follows on this thread stores the same descriptor: store() compares.
      std::lock_guard lock(impl_->verify_mutex);
      impl_->verify_expected.insert_or_assign(descriptor, std::vector<std::uint8_t>(data, data + size));
      return {nullptr, 0};
    }
    return {data, size};
  } catch (...) {
    return {nullptr, 0};
  }
}

bool PortableBlockCache::accepting() const noexcept {
  return impl_->writer && impl_->end_published.load(std::memory_order_relaxed) < kFileLimit;
}

bool PortableBlockCache::contains(std::uint64_t descriptor) noexcept {
  if (impl_->startup(descriptor).size) return true;
  auto& shard = impl_->shard(descriptor);
  const auto* filter = shard.published.load(std::memory_order_acquire);
  const auto hash = record_hash(descriptor);
  if (!filter || !filter->possible(hash)) return false;
  if (filter->known_mapped(hash, descriptor)) return true;
  std::shared_lock lock(shard.lock);
  return shard.index.contains(descriptor) || shard.unwritten(descriptor);
}

bool PortableBlockCache::explored(std::uint64_t descriptor) const noexcept {
  if (!impl_->explored_end) return false;
  const auto record = impl_->startup(descriptor);
  return record.size && record.offset < impl_->explored_end && !impl_->explored_exceptions.contains(descriptor);
}

bool PortableBlockCache::mark_explored(const std::function<bool(std::uint64_t)>& explored) noexcept {
  try {
    return impl_->mark_explored(explored);
  } catch (...) {
    return false;
  }
}

PortableBlockCache::CopyResult PortableBlockCache::try_copy(std::uint64_t descriptor, std::vector<std::uint8_t>& out) noexcept {
  try {
    if (const auto record = impl_->startup(descriptor); record.size)
      return impl_->decode(impl_->view + record.offset, record.size, out) ? CopyResult::copied : CopyResult::invalid;
    auto& shard = impl_->shard(descriptor);
    const auto* filter = shard.published.load(std::memory_order_acquire);
    if (!filter || !filter->possible(record_hash(descriptor))) return CopyResult::missing;
    const std::uint8_t* record = nullptr;
    {
      std::shared_lock lock(shard.lock);
      if (const auto* bytes = shard.unwritten(descriptor)) {
        out = *bytes;
        return CopyResult::copied;
      }
      if (const auto it = shard.index.find(descriptor); it != shard.index.end()) record = it->second;
    }
    if (!record) return CopyResult::missing;
    return impl_->decode_written(record, descriptor, out) ? CopyResult::copied : CopyResult::invalid;
  } catch (...) {
    return CopyResult::invalid;
  }
}

std::uint64_t PortableBlockCache::unwritten_bytes() const noexcept { return impl_->backlog.bytes(); }

void PortableBlockCache::wait_for_writer() { impl_->backlog.wait_for_room(); }

void PortableBlockCache::flush() noexcept {
  try {
    std::unique_lock held(impl_->mutex);
    impl_->write_pending(held);
    impl_->report_sharing();
  } catch (...) {}
}
} // namespace venture
