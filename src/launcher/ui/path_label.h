#pragma once
#include <string>
#include <string_view>
#include <utility>

namespace venture::launcher::ui {
// The leaf borrows the original path. Measure the two parts in their respective fonts.
template <class ParentWidth, class LeafWidth>
std::pair<std::string, std::string_view> path_parts(const std::string& path, float width,
                                                    ParentWidth parent_width, LeafWidth leaf_width) {
  const auto end = path.find_last_not_of("/\\");
  const auto split = end == std::string::npos ? 0 : path.find_last_of("/\\", end) + 1;
  auto leaf = std::string_view(path).substr(split);
  const float room = width - leaf_width(leaf);
  std::string parent = path.substr(0, split);
  if (parent_width(parent) > room) {
    parent = "…";
    // Walk backwards by whole directories, retaining the drive on Windows.
    const auto drive = path.size() > 2 && path[1] == ':' ? path.substr(0, 2) : std::string{};
    for (auto at = split; at > drive.size();) {
      at = path.find_last_of("/\\", at - 1);
      if (at == std::string::npos) break;
      auto candidate = drive + "…" + path.substr(at, split - at);
      if (parent_width(candidate) > room) break;
      parent = std::move(candidate);
    }
    // A filename alone can exceed the field. Keep its suffix, including the extension.
    if (parent_width(parent) > room) {
      const auto available = width - parent_width(parent);
      auto start = leaf.size();
      while (start) {
        auto prev = start - 1;
        while (prev && (static_cast<unsigned char>(leaf[prev]) & 0xc0) == 0x80) --prev;
        if (leaf_width(leaf.substr(prev)) > available) break;
        start = prev;
      }
      leaf.remove_prefix(start);
    }
  }
  return {std::move(parent), leaf};
}
}  // namespace venture::launcher::ui
