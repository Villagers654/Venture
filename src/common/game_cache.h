// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common/paths.h"
#include <vector>

namespace venture::library { struct Install; }
namespace venture::game_cache {
// Empty keeps each game's cache with that installation, including pinned
// builds and games outside the default library. A chosen folder is a parent,
// never itself a cache: it may contain Venture, a library or unrelated files.
inline constexpr auto name = ".venture-cache";
// Keep runtime files separate from the cover a library scan may cache before
// this installation has ever been prepared or run.
inline constexpr auto runtime = "runtime";
inline constexpr const char *art_files[] = {".image", "_icon.image", "_hero.image", ".nocover", ".noicon"};
fs::path location(const Json &settings);
fs::path saved_location(const fs::path &data);
void check_location(const fs::path &folder);
fs::path directory(const fs::path &install, const fs::path &folder,
                   std::string_view package, std::string_view version);
fs::path account_directory(const fs::path &cache, std::string_view account);
fs::path artwork(const fs::path &data, const fs::path &folder, const library::Install &install,
                 const fs::path &previous = {});
// For a player reading an external library, stage the verified snapshot and
// signed APK in the app's private cache, still separated by game and version.
fs::path headset_directory(const library::Install &install, const fs::path &private_cache = {});
// Other installations sharing the same disk budget for translated code.
std::vector<fs::path> other_caches(const fs::path &cache, std::string_view package);

// Called before a launch or background preparation. Old profile caches can
// be reused, but saves and the other accounts' files must stay in place.
fs::path prepare(const fs::path &data, const fs::path &install,
                 std::string_view package, std::string_view version,
                 const fs::path &account_data, std::string_view account);
// The installation itself (including its default cache) goes with uninstall.
// Retire any cache of this version still kept separately.
void uninstall(const fs::path &data, std::string_view package, std::string_view version);
void remove_account(const fs::path &install, const fs::path &folder, std::string_view package,
                    std::string_view version, std::string_view account);
} // namespace venture::game_cache
