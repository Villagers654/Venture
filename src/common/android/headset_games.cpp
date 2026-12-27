#include "common/android/headset_games.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#include "common/digest.h"
#include "common/json.h"
#include "common/log.h"
#include "common/meta/store.h"
#include "common/paths.h"

namespace venture::android {
std::filesystem::path headset_games_file(const std::filesystem::path& data) {
  return data / "headset" / "games.json";
}

std::vector<HeadsetGame> load_headset_games(const std::filesystem::path& data) {
  std::vector<HeadsetGame> games;
  std::ifstream in(headset_games_file(data), std::ios::binary);
  if (!in) return games;
  std::stringstream text;
  text << in.rdbuf();
  try {
    const auto root = parse_json(text.str());
    for (const auto& entry : field(root, "games")) {
      HeadsetGame game{str(entry, "package"), str(entry, "appId"), str(entry, "binaryId"),
                       static_cast<std::int64_t>(number(entry, "versionCode")), str(entry, "versionName"),
                       str(entry, "account")};
      if (!game.package.empty()) games.push_back(std::move(game));
    }
  } catch (const std::exception&) {
    log::warn("headset", "{} is unreadable; no installed games are known", headset_games_file(data).string());
    games.clear();
  }
  return games;
}

void save_headset_games(const std::filesystem::path& data, const std::vector<HeadsetGame>& games) {
  Json list = Json::array();
  for (const auto& game : games)
    list.push_back({{"package", game.package}, {"appId", game.app_id}, {"binaryId", game.binary_id},
                    {"versionCode", game.version_code}, {"versionName", game.version_name},
                    {"account", game.account}});
  const auto file = headset_games_file(data);
  std::filesystem::create_directories(file.parent_path());
  paths::atomic_write(file, Json{{"version", 1}, {"games", list}}.dump(2) + '\n');
}

std::optional<HeadsetGame> find_headset_game(const std::filesystem::path& data, std::string_view package) {
  for (auto& game : load_headset_games(data))
    if (game.package == package) return std::move(game);
  return std::nullopt;
}

void record_headset_game(const std::filesystem::path& data, const HeadsetGame& game) {
  auto games = load_headset_games(data);
  std::erase_if(games, [&](const HeadsetGame& g) { return g.package == game.package; });
  games.push_back(game);
  std::ranges::sort(games, {}, &HeadsetGame::package);
  save_headset_games(data, games);
}

std::string player_package(std::string_view game_package) {
  if (!paths::safe_package(game_package) || game_package.starts_with(kPlayerPrefix))
    throw std::runtime_error("Invalid game package for Venture Play.");
  const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(game_package.data()), game_package.size());
  return std::string(kPlayerPrefix) + "g" + digest::sha256(bytes).substr(0, 32);
}

ExpansionNames player_expansions(const meta::Plan& plan) {
  ExpansionNames names;
  const auto player = player_package(plan.package);
  const auto suffix = "." + plan.package + ".obb";
  const auto digits = [](std::string_view n) {
    return !n.empty() && n.find_first_not_of("0123456789") == std::string_view::npos;
  };
  for (const auto& f : plan.files) {
    if ((f.kind != "obb" && f.kind != "asset") || !f.name.ends_with(suffix)) continue;
    // Unreal can distribute the patch and overflow1, overflow2, ... as
    // required Meta assets. Some catalogs omit the version entirely.
    // Preserve any expansion version, which can predate the installed APK.
    const auto prefix = std::string_view(f.name).substr(0, f.name.size() - suffix.size());
    const auto dot = prefix.find('.');
    if (dot != prefix.npos && !digits(prefix.substr(dot + 1))) continue;
    const auto kind = prefix.substr(0, dot);
    if (kind != "main" && kind != "patch" &&
        !(kind.starts_with("overflow") && digits(kind.substr(8)))) continue;
    names.emplace(f.name, std::string(prefix) + "." + player + ".obb");
  }
  for (const auto& [_, target] : names)
    if (std::ranges::find(plan.files, target, &meta::File::name) != plan.files.end())
      throw std::runtime_error("An expansion filename conflicts with another file in this game.");
  return names;
}

void register_player(const std::filesystem::path& data, const HeadsetGame& game) {
  save_headset_games(data / "players" / player_package(game.package), {game});
}

std::optional<HeadsetGame> find_player(const std::filesystem::path& data, std::string_view caller) {
  if (!caller.starts_with(kPlayerPrefix) || !paths::safe_package(caller)) return std::nullopt;
  auto entries = load_headset_games(data / "players" / paths::from_utf8(caller));
  if (entries.size() != 1 || !paths::safe_package(entries[0].package) ||
      entries[0].package.starts_with(kPlayerPrefix) || player_package(entries[0].package) != caller)
    return std::nullopt;
  return std::move(entries[0]);
}
}  // namespace venture::android
