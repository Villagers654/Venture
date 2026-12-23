#pragma once
#include "common/paths.h"
#include <span>
namespace venture {
struct SaveMigration {
  std::size_t moved = 0, conflicts = 0, deferred = 0;
};
// Idempotent same-volume moves. Unreadable, linked or busy roots stay in place.
SaveMigration migrate_saves(const fs::path &data, std::string_view primary,
                            bool adopt_local = false);
// A game's app data and saves: <data>/data/users/<key>/<package>. A version
// pinned beside the game's own install (meta::Plan::pinned) has its own,
// <package>@<pin> with `pin` its installation folder name, so an older build
// never reads or downgrades the current save.
fs::path account_data_dir(const fs::path &data, std::string_view key,
                          std::string_view package, std::string_view pin = {});
// Where Venture keeps a game's mods (common/library/mods.h): <data>/mods/<package>,
// and for a pinned version <package>@<pin> as account_data_dir names it: mods
// are made for one game version. Outside every installation, so downloads,
// updates and their size checks never see or overwrite them. Players manage
// mods in the launcher, not in this folder.
fs::path mods_dir(const fs::path &data, std::string_view package, std::string_view pin = {});
// The installed OBB or PAK asset, or its same-named replacement in the selected folder.
fs::path obb_source(const fs::path& installed, const fs::path& overrides);
// Reconcile a dedicated Java/native OBB directory with the installed plan.
// A main Unreal expansion with loose PAK mods gets its own cached ZIP view.
// Hard links are an optimization; other filesystems use atomically published copies.
// Files the game created there stay; expansion/asset files no longer installed go.
void sync_obb_view(const fs::path& install, const fs::path& view,
                   std::span<const std::string> names, const fs::path& overrides = {});
void publish_obb_file(const fs::path& source, const fs::path& view);
// Where an installation's view goes: `view` when its folder can hard-link the
// installed files, else beside the installation under .obb/<account>, so a games
// folder on another drive never fills the data drive with copies. Copies an
// earlier fallback left at `view` are removed.
// Gives the game its own copy of a published expansion/asset entry before it
// first writes to it (the entry is otherwise a hard link into the install).
// Later syncs keep that copy while the installed file is unchanged.
void detach_obb_file(const fs::path& view, std::string_view name);
fs::path obb_view_for(const fs::path& install, const fs::path& view, std::string_view account);
void remove_cached_obb_aliases(const fs::path& data, std::string_view package);
// Removes dedicated OBB views (including legacy cache views), preserving saves.
// `pin`: those of that pinned version (see account_data_dir).
void remove_obb_aliases(const fs::path &data, std::string_view package,
                        const fs::path &install, std::string_view pin = {});
} // namespace venture
