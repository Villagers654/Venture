#pragma once
// The Android 2D framework (layoutlib, docs/design/layoutlib.md) as a component
// downloaded the first time a 2D app needs it, not part of every download: its
// fonts, ICU data, framework resources and natives are about 260 MB.
//
// A build tree stages it beside the runtime (bin/layoutlib/layoutlib.jar) and
// uses it there. A release instead carries bin/layoutlib.json, written by
// tools/package_release.py:
//   {"url": "https://github.com/.../Venture-layoutlib-windows64.zip",
//    "sha256": "<64 hex>", "size": <bytes>}
// and the archive (a layoutlib/ tree) is a file of the same GitHub release. It
// unpacks once into <data>/components/layoutlib-<first 16 hex of its SHA-256>,
// so a release with other 2D files never uses an older copy.
#include "common/paths.h"
#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace venture::layoutlib_component {
struct Manifest {
  std::string url, sha256;
  std::uint64_t size = 0;
};
// bin/layoutlib.json, when this copy gets layoutlib on demand.
std::optional<Manifest> manifest(const fs::path &bin);
// The installed component's folder for that manifest.
fs::path folder(const fs::path &data, const Manifest &m);
// layoutlib.jar: the build tree's, else the installed component's; empty when neither.
fs::path find(const fs::path &bin, const fs::path &data);
// Downloads, checks and unpacks the component when it is missing; returns
// layoutlib.jar, or empty when this copy has no layoutlib at all (no manifest:
// an arm64 build). Throws when the download or its check fails.
using Progress = std::function<void(std::uint64_t done, std::uint64_t total)>;
fs::path ensure(const fs::path &bin, const fs::path &data, std::stop_token stop = {},
                const Progress &progress = {}, const fs::path &local_archive = {});
// Unpacks a downloaded archive into `target` (through a sibling temporary folder
// and one rename); every member must stay inside it. Exposed for tests.
void unpack(const fs::path &archive, const fs::path &target, std::stop_token stop = {});

// Games that need Android 2D support although their APK does not show it: their
// Android main thread died on Android API that only the 2D class path has
// (java/app_launcher.cpp). Their later launches get AOSP's views, and the
// launcher offers the component for them as for any 2D app.
bool needs_2d(const fs::path &data, std::string_view package);
void mark_needs_2d(const fs::path &data, std::string_view package);

// bin/android-2d-index.txt (tools/layoutlib/Android2dIndex.java): the Android
// API the 2D class path has and Venture's own framework does not.
struct Index {
  std::unordered_set<std::string> entries;
  std::unordered_map<std::string, std::string> parents;  // a class's superclass on the 2D side
};
std::optional<Index> read_index(const fs::path &file);
// What an uncaught throwable (its class name and message, as HotSpot words them)
// says was missing, when the index lists it: "android/widget/Switch",
// "android/view/View.animate()Landroid/view/ViewPropertyAnimator;". Empty for
// anything else, including the messages that do not name the class.
std::string missing_2d_api(const Index &index, std::string_view kind, std::string_view message);
}  // namespace venture::layoutlib_component
