#include "common/library/obb_paks.h"
#include "common/file_ops.h"
#include "common/log.h"
#include <miniz.h>
#include <algorithm>
#include <map>
#include <set>

namespace venture::mods {
namespace {
std::string lower(std::string text) {
  for (char &c : text)
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  return text;
}

// A ZIP can list the Paks directory explicitly or just contain its files.
// A repacked expansion may have only ~mods entries under that directory.
// Never put player files in an Engine directory or guess between projects.
std::string project_paks(mz_zip_archive &zip) {
  std::string directory;
  for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
    mz_zip_archive_file_stat stat{};
    if (!mz_zip_reader_file_stat(&zip, i, &stat)) return {};
    const std::string name = stat.m_filename;
    const auto slash = name.rfind('/');
    if (slash == name.npos || (!name.ends_with('/') && !lower(name).ends_with(".pak"))) continue;
    auto parent = name.substr(0, slash + 1);
    constexpr std::string_view mods = "~mods/";
    if (parent.ends_with("/~mods/")) parent.resize(parent.size() - mods.size());
    const auto path = lower(parent);
    constexpr std::string_view suffix = "/content/paks/";
    if (path != "content/paks/") {
      if (!path.ends_with(suffix)) continue;
      const auto project = path.substr(0, path.size() - suffix.size());
      if (!paths::safe_name(project) || project == "engine") continue;
    }
    if (!directory.empty() && directory != parent) return {};
    directory = parent;
  }
  return directory;
}
} // namespace

ObbPaks obb_paks(const fs::path &folder, std::span<const std::string> names) {
  if (folder.empty()) return {};
  ObbPaks result;
  std::set<std::string> installed;
  for (const auto &name : names) {
    const auto key = lower(name);
    if (key.ends_with(".pak")) installed.insert(key);
    if (key.starts_with("main.") && key.ends_with(".obb")) {
      if (!result.main.empty()) return {};
      result.main = name;
    }
  }
  if (result.main.empty()) return {};
  // Only the selected directory and an explicit ~mods directory. Mod packs
  // often have mutually exclusive variants in other subdirectories.
  std::map<std::string, fs::path> selected;
  for (const auto &dir : {folder, folder / "~mods"}) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec) || is_link(dir)) continue;
    for (const auto &entry : fs::directory_iterator(dir)) {
      const auto name = paths::utf8(entry.path().filename());
      const auto key = lower(name);
      if (!key.ends_with(".pak") || !paths::safe_name(name) || installed.contains(key) ||
          is_link(entry.path()) || !entry.is_regular_file() || !entry.file_size()) continue;
      if (!selected.emplace(key, entry.path()).second)
        throw std::runtime_error("Duplicate PAK mod in the mods folder and ~mods: " + name);
    }
  }
  for (const auto &[key, path] : selected) result.files.push_back(path);
  if (!result.files.empty())
    log::info("mods", "Found {} loose PAK mod(s) for {}", result.files.size(), result.main);
  return result;
}

bool write_obb_with_paks(const fs::path &source, const fs::path &output, std::span<const fs::path> files) {
  mz_zip_archive reader{};
  if (!mz_zip_reader_init_file(&reader, paths::utf8(paths::io_path(source)).c_str(), 0)) return false;
  struct Close { mz_zip_archive &zip; ~Close() { mz_zip_reader_end(&zip); } } close{reader};
  auto root = project_paks(reader);
  if (root.empty()) return false;
  root += "~mods/";
  std::set<std::string> replaced;
  for (const auto &file : files) replaced.insert(lower(root + paths::utf8(file.filename())));

  // Older Unreal readers use 32-bit ZIP offsets. Don't silently upgrade a
  // regular expansion to ZIP64. Reject oversized payloads before copying GBs,
  // then check the actual archive including its headers and central directory.
  const bool zip64 = mz_zip_is_zip64(&reader);
  constexpr auto too_large = "The mods would exceed the expansion's 4 GiB limit. Remove some PAKs or use a smaller base OBB.";
  if (!zip64) {
    std::uint64_t room = UINT32_MAX;
    auto reserve = [&](std::uint64_t size) {
      if (size > room) throw std::runtime_error(too_large);
      room -= size;
    };
    for (const auto &file : files) reserve(fs::file_size(file));
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&reader); ++i) {
      mz_zip_archive_file_stat stat{};
      if (!mz_zip_reader_file_stat(&reader, i, &stat)) throw std::runtime_error("Unreadable OBB member.");
      if (!replaced.contains(lower(stat.m_filename))) reserve(stat.m_comp_size);
    }
  }
  log::info("mods", "Adding {} PAK mod(s) to {} in a launch copy of {}", files.size(), root,
            paths::utf8(source.filename()));
  mz_zip_archive writer{};
  const auto flags = zip64 ? MZ_ZIP_FLAG_WRITE_ZIP64 : 0;
  if (!mz_zip_writer_init_file_v2(&writer, paths::utf8(paths::io_path(output)).c_str(), 0, flags))
    throw std::runtime_error("Could not create the expansion file for the PAK mods.");
  struct Finish { mz_zip_archive &zip; ~Finish() { if (zip.m_pState) mz_zip_writer_end(&zip); } } finish{writer};
  // Copy the archived bytes in bounded chunks, without expanding the base
  // game into memory or ever opening an installed or user OBB for writing.
  bool has_directory = false;
  for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&reader); ++i) {
    mz_zip_archive_file_stat stat{};
    if (!mz_zip_reader_file_stat(&reader, i, &stat)) throw std::runtime_error("Unreadable OBB member.");
    if (replaced.contains(lower(stat.m_filename))) continue;
    if (stat.m_filename == root) has_directory = true;
    if (!mz_zip_writer_add_from_zip_reader(&writer, &reader, i))
      throw std::runtime_error("Could not copy the expansion for PAK mods. Check the available disk space.");
  }
  if (!has_directory && !mz_zip_writer_add_mem(&writer, root.c_str(), nullptr, 0, 0))
    throw std::runtime_error("Could not create the ~mods directory in the expansion.");
  for (const auto &file : files) {
    const auto name = root + paths::utf8(file.stem()) + ".pak";
    // Unreal reads by offset. Store each PAK uncompressed with its size
    // in the local header, as for a manually packed Android expansion.
    if (!mz_zip_writer_add_file(&writer, name.c_str(), paths::utf8(paths::io_path(file)).c_str(),
                                nullptr, 0, mz_uint(MZ_NO_COMPRESSION) | MZ_ZIP_FLAG_WRITE_HEADER_SET_SIZE))
      throw std::runtime_error("Could not add " + paths::utf8(file.filename()) + " to the expansion.");
  }
  if (!mz_zip_writer_finalize_archive(&writer))
    throw std::runtime_error("Could not finish the expansion file for the PAK mods.");
  if (!zip64 && (mz_zip_is_zip64(&writer) || mz_zip_get_archive_size(&writer) > UINT32_MAX))
    throw std::runtime_error(too_large);
  if (!mz_zip_writer_end(&writer)) throw std::runtime_error("Could not close the expansion file for the PAK mods.");
  return true;
}
} // namespace venture::mods
