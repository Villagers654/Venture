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
  history.add({monotonic_ns(), offset, result, requested, thread ? thread->tid() : 0, op, crc, unity_fs});
}

void dump() {
  History recent;
  {
    std::lock_guard lock(mutex);
    if (!history.take(recent)) return;
  }
  const auto now = monotonic_ns();
  // Reopen the guest-visible file independently of the VFS and its shared
  // cursor. Compare the same prefix and look for nearby misaligned headers.
  std::ifstream in(process_config().obb_dir / "footlong.base.hdog", std::ios::binary | std::ios::ate);
  log::info("bundle-io", "footlong.base.hdog snapshot={} size={} error_tid={}", recent.dumps,
            static_cast<std::int64_t>(in.tellg()), GuestThread::current() ? GuestThread::current()->tid() : 0);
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
