#include "launcher/ui/path_label.h"
#include <doctest/doctest.h>

namespace {
auto bytes = [](std::string_view text) { return float(text.size()); };
}

TEST_CASE("Location previews keep the destination and whole parent directories") {
  using venture::launcher::ui::path_parts;
  const std::string folder = "/home/alex/Steam Library/SteamVR/";
  auto [prefix, name] = path_parts(folder, 100, bytes, bytes);
  CHECK(prefix == "/home/alex/Steam Library/");
  CHECK(name == "SteamVR/");
  CHECK(prefix + std::string(name) == folder);
  auto [shortened, tail] = path_parts(folder, 26, bytes, bytes);
  CHECK(shortened == "…/Steam Library/");
  CHECK(tail == name);
  const std::string windows = R"(D:\Library\Games\Summit)";
  CHECK(path_parts(windows, 18, bytes, bytes).first == R"(D:…\Games\)");
}

TEST_CASE("Location previews preserve complete UTF-8 characters and extensions") {
  using venture::launcher::ui::path_parts;
  const std::string file = "/games/日本語.apk";
  CHECK(path_parts(file, 12, bytes, bytes).second == "語.apk");
  CHECK(path_parts(file, 9, bytes, bytes).second == ".apk");
  const std::string root = "/";
  CHECK(path_parts(root, 20, bytes, bytes).second == "/");
  const std::string bare = "adb";
  CHECK(path_parts(bare, 20, bytes, bytes).first.empty());
}
