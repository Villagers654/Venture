#pragma once
#include "common/paths.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace venture::android {
// An APK whose file server stops partway: Meta's storage keeps only the first 10 or 20 MB of some
// Gear VR era builds (CubeyTube 2, Art Plunge), and every request past that point fails. When
// what did arrive holds everything Venture runs, the APK is rebuilt from it.
struct Member {
  std::string name;
  std::vector<std::uint8_t> data;
};
struct Salvage {
  bool ok = false;
  std::string reason;              // why the part cannot be used, when !ok
  std::string lost;                // the member the transfer stopped in
  std::uint64_t size = 0;          // the rebuilt APK's size
  std::uint64_t members = 0;       // members kept
};
// Rebuilds `part` (the first bytes of an APK of `declared` bytes) into `out`: every member that
// arrived whole, then `extra` (stored), then a new central directory. Refused unless the
// manifest and code arrived, the transfer stopped in a native library of an ABI Venture does not
// run (x86, mips) or in the signature files, the ABIs Venture runs are present when the APK has
// libraries, and too little was left to hold more than signature files.
Salvage salvage_truncated_apk(const fs::path &part, std::uint64_t declared, const fs::path &out,
                              const std::vector<Member> &extra = {});
// The signing certificate members (META-INF/*.RSA, *.DSA, *.EC) of an APK on disk.
std::vector<Member> signing_members(const fs::path &apk);
// The same, read through `fetch(offset, length)` from an APK of `size` bytes elsewhere: its end
// of central directory, its central directory, then each certificate member.
std::vector<Member> signing_members(
    std::uint64_t size, const std::function<std::string(std::uint64_t, std::uint64_t)> &fetch);
}  // namespace venture::android
