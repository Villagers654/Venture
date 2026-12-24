#include "bundle_trace.h"
#include "common/log.h"
#include "core/process.h"
#include "core/thread.h"
#include <algorithm>
#include <fstream>
#include <zlib.h>
#include "core/wait.h"
#include <cstring>
#include <mutex>

namespace venture::hle::libc::bundle_trace {
namespace {
std::mutex mutex;
History history;
struct Totals {
  std::uint64_t reads{}, high{}, crossing{}, short_reads{}, errors{}, headers{};
};
Totals totals;
constexpr std::int64_t sample = 4096;
std::uint32_t checksum(const void* data, std::int64_t n) {
  return static_cast<std::uint32_t>(crc32(0, static_cast<const Bytef*>(data), static_cast<uInt>(n)));
}
}  // namespace

void record(const char* op, std::int64_t offset, std::uint64_t requested, std::int64_t result, const void* data) {
  auto* thread = GuestThread::current();
  const bool unity_fs = data && result >= 8 && std::memcmp(data, "UnityFS", 8) == 0;
  const auto crc = data && result > 0 ? checksum(data, std::min(result, sample)) : 0;
  std::lock_guard lock(mutex);
  if (result < 0) ++totals.errors;
  if (requested) {
    constexpr std::int64_t boundary = 1LL << 31;
    ++totals.reads;
    if (offset >= boundary) ++totals.high;
    if (offset >= 0 && offset < boundary && result > boundary - offset) ++totals.crossing;
    if (result >= 0 && static_cast<std::uint64_t>(result) < requested) ++totals.short_reads;
    if (unity_fs) ++totals.headers;
  }
  history.add({monotonic_ns(), offset, result, requested, thread ? thread->tid() : 0, op, crc, unity_fs});
}

void dump() {
  History recent;
  Totals stats;
  {
    std::lock_guard lock(mutex);
    if (!history.take(recent)) return;
    stats = totals;
  }
  const auto now = monotonic_ns();
  // Reopen the guest-visible file independently of the VFS and its shared
  // cursor. Compare the same prefix and look for nearby misaligned headers.
  std::ifstream in(process_config().obb_dir / "footlong.base.hdog", std::ios::binary | std::ios::ate);
  log::info("bundle-io", "footlong.base.hdog snapshot={} size={} error_tid={}", recent.dumps,
            static_cast<std::int64_t>(in.tellg()), GuestThread::current() ? GuestThread::current()->tid() : 0);
  log::info("bundle-io", "snapshot={} reads={} at_or_above_2GiB={} crossing_2GiB={} short_reads={} errors={} UnityFS_starts={}",
            recent.dumps, stats.reads, stats.high, stats.crossing, stats.short_reads, stats.errors, stats.headers);
  std::array<char, 2 * sample> bytes{};
  for (unsigned i = 0; i < recent.count; ++i) {
    const auto& e = recent.oldest(i);
    log::info("bundle-io", "snapshot={} index={} us_ago={} tid={} op={} offset={} requested={} result={} starts_UnityFS={}",
              recent.dumps, i, (now - e.time_ns) / 1000, e.tid, e.op, e.offset, e.requested, e.result, e.unity_fs);
    if (!e.requested || e.offset < 0 || !in.is_open()) continue;
    const auto start = std::max<std::int64_t>(0, e.offset - sample);
    in.clear();
    in.seekg(start);
    in.read(bytes.data(), bytes.size());
    const auto n = static_cast<std::size_t>(in.gcount());
    const auto index = static_cast<std::size_t>(e.offset - start);
    const auto available = n > index ? n - index : 0;
    const auto length = std::clamp<std::int64_t>(e.result, 0, sample);
    const auto magic = std::string_view(bytes.data(), n).find(std::string_view("UnityFS", 8));
    const auto disk_crc = checksum(bytes.data() + index, std::min<std::size_t>(available, length));
    log::info("bundle-io", "snapshot={} index={} sampled={} disk_available={} guest_crc32={:08x} disk_crc32={:08x} nearby_UnityFS_offset={}",
              recent.dumps, i, length, available, e.crc, disk_crc,
              magic == std::string_view::npos ? -1 : start + static_cast<std::int64_t>(magic));
  }
}
}  // namespace venture::hle::libc::bundle_trace
