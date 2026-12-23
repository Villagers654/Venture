#pragma once
#include "common/paths.h"
#include <span>
#include <vector>

namespace venture::mods {
// Additional PAKs go in the main Unreal expansion. Standalone assets named
// in the install plan continue to use the normal replacement path.
struct ObbPaks {
  std::string main;
  std::vector<fs::path> files;
};
ObbPaks obb_paks(const fs::path &folder, std::span<const std::string> names);
// Write a private launch copy. Returns false for an unrelated OBB format.
bool write_obb_with_paks(const fs::path &source, const fs::path &output, std::span<const fs::path> files);
} // namespace venture::mods
