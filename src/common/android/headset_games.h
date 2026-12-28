// The games Venture installed on this headset (Android APK): adapted and
// signed with the user's game key, then installed through PackageInstaller
// (docs/design/native-headsets.md, 5.2). The Platform broker serves only
// these packages, for the account each was installed for.
#pragma once
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace venture::meta {
struct Plan;
}
namespace venture::android {
struct HeadsetGame {
  std::string package;
  std::string app_id;
  std::string binary_id;
  std::int64_t version_code = 0;
  std::string version_name;
  std::string account;  // the account key whose Meta session serves its Platform calls
  bool operator==(const HeadsetGame&) const = default;
};

// A player has a separate Android identity. Only the launcher records the
// signed game's store identity. Never accept a package name from a caller.
inline constexpr std::string_view kPlayerPrefix = "org.venture_emu.play.";
std::string player_package(std::string_view game_package);
// Catalog name to installed filename. The store can list expansions as
// assets. Keep its original names for requests and map only physical paths.
using ExpansionNames = std::map<std::string, std::string>;
ExpansionNames player_expansions(const meta::Plan& plan);
void register_player(const std::filesystem::path& data, const HeadsetGame& game);
std::optional<HeadsetGame> find_player(const std::filesystem::path& data, std::string_view caller);

// <data dir>/headset/games.json
std::filesystem::path headset_games_file(const std::filesystem::path& data);
// Missing or unreadable: no games. Entries without a package are skipped.
std::vector<HeadsetGame> load_headset_games(const std::filesystem::path& data);
void save_headset_games(const std::filesystem::path& data, const std::vector<HeadsetGame>& games);
std::optional<HeadsetGame> find_headset_game(const std::filesystem::path& data, std::string_view package);
// Adds or replaces the entry for game.package.
void record_headset_game(const std::filesystem::path& data, const HeadsetGame& game);
}  // namespace venture::android
