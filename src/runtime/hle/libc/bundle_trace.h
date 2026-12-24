#pragma once
#include <array>
#include <cstdint>
#include <string_view>

namespace venture::hle::libc::bundle_trace {
// H3VR2 #290. The archive contains many bundles. A successful OS read can
// still return a header Unity rejects. Keep metadata only, never game bytes.
inline bool matches(std::string_view path) {
  return path.ends_with("/footlong.base.hdog");
}
inline bool failure(std::string_view message) {
  return message.find("footlong.base.hdog") != message.npos &&
         (message.find("Unable to read header from archive file:") != message.npos ||
          message.find("Failed to read data for the AssetBundle") != message.npos);
}
struct Event {
  std::int64_t time_ns, offset, result;
  std::uint64_t requested;
  std::int32_t tid;
  const char* op;
  std::uint32_t crc;
  bool unity_fs;
};
struct History {
  std::array<Event, 24> events{};
  unsigned next = 0, count = 0, dumps = 0;
  void add(Event event) {
    events[next] = event;
    next = (next + 1) % events.size();
    if (count < events.size()) ++count;
  }
  // Unity often emits both errors for a single load. Drain once and cap
  // repeated failures so they cannot crowd other evidence out of the report.
  bool take(History& snapshot) {
    if (!count || dumps >= 6) return false;
    ++dumps;
    snapshot = *this;
    count = 0;
    return true;
  }
  const Event& oldest(unsigned i) const {
    return events[(next + events.size() - count + i) % events.size()];
  }
};
void record(const char* op, std::int64_t offset, std::uint64_t requested, std::int64_t result,
            const void* data = nullptr);
inline void seek(std::int64_t offset, int whence, std::int64_t result) {
  record(whence == 0 ? "seek_set" : whence == 1 ? "seek_cur" : "seek_end", offset, 0, result);
}
void dump();
}  // namespace venture::hle::libc::bundle_trace
