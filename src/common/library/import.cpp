#include "common/library/import.h"

#include "common/android/archive.h"
#include "common/game_cache.h"
#include "common/log.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>

namespace venture::import {
namespace {
std::string lower(std::string s) {
  std::ranges::transform(s, s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}
bool is_apk(const fs::path &p) { return lower(paths::utf8(p.extension())) == ".apk"; }
constexpr std::size_t kScanLimit = 20000;  // directory entries looked at per pick

// Streams `file`, read at `path`, from `offset`.
void read_file(const fs::path &path, const SourceFile &file, std::uint64_t offset,
               const std::function<void(std::span<const std::uint8_t>)> &sink, std::stop_token stop) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("Could not read " + file.name + " from the import folder.");
  in.seekg(std::streamoff(offset));
  // Size small reads to the file plus one byte so the final read still
  // sees EOF. Keep the existing 1 MiB chunks for large files.
  constexpr std::size_t max_block = 1 << 20;
  const auto capacity = file.size < max_block ? static_cast<std::size_t>(file.size) + 1 : max_block;
  // The sink only sees the bytes counted by gcount(), all supplied by read().
  auto buffer = std::make_unique_for_overwrite<std::uint8_t[]>(capacity);
  std::uint64_t total = offset;
  while (in) {
    if (stop.stop_requested()) throw std::runtime_error("Transfer paused.");
    in.read(reinterpret_cast<char *>(buffer.get()), std::streamsize(capacity));
    const auto n = std::size_t(in.gcount());
    if (!n) break;
    total += n;
    if (total > file.size) break;  // A formerly small file may have grown.
    sink({buffer.get(), n});
  }
  if (in.bad() || total != file.size)
    throw std::runtime_error(file.name + " changed or could not be read while importing.");
}

// Loose files on this computer.
class LocalSource final : public Source {
public:
  explicit LocalSource(fs::path picked) : picked_(std::move(picked)) {}
  std::string spec() const override { return "path:" + paths::utf8(picked_); }
  std::string describe() const override { return paths::utf8(picked_); }

protected:
  void read_from(const SourceFile &file, std::uint64_t offset,
                 const std::function<void(std::span<const std::uint8_t>)> &sink,
                 std::stop_token stop) const override {
    read_file(paths::from_utf8(file.location), file, offset, sink, stop);
  }

private:
  fs::path picked_;
};

std::shared_ptr<const Documents> &documents() {
  static std::shared_ptr<const Documents> value;
  return value;
}

// Picked documents (Documents): each file's location is its address.
class DocumentSource final : public Source {
public:
  DocumentSource(std::string picks, std::string shown, std::shared_ptr<const Documents> documents)
      : picks_(std::move(picks)), shown_(std::move(shown)), documents_(std::move(documents)) {}
  std::string spec() const override { return "path:" + picks_; }
  std::string describe() const override { return shown_; }

protected:
  void read_from(const SourceFile &file, std::uint64_t offset,
                 const std::function<void(std::span<const std::uint8_t>)> &sink,
                 std::stop_token stop) const override {
    const auto path = documents_->open(file.location);
    if (!path) throw std::runtime_error("Could not open " + file.name + ". Pick the game's files again.");
    read_file(*path, file, offset, sink, stop);
  }

private:
  std::string picks_, shown_;
  std::shared_ptr<const Documents> documents_;
};

// Members of a ZIP archive.
class ArchiveSource final : public Source {
public:
  // `picked` is the pick it came from, `shown` its name for the user, and
  // `keep` whatever keeps the archive's file readable (a picked document).
  ArchiveSource(std::string picked, std::string shown, std::shared_ptr<android::Archive> archive,
                std::shared_ptr<const void> keep = {})
      : picked_(std::move(picked)), shown_(std::move(shown)), archive_(std::move(archive)), keep_(std::move(keep)) {}
  std::string spec() const override { return "path:" + picked_; }
  std::string describe() const override { return shown_; }

protected:
  void read_from(const SourceFile &file, std::uint64_t offset,
                 const std::function<void(std::span<const std::uint8_t>)> &sink,
                 std::stop_token stop) const override {
    const auto *entry = archive_->find(file.location);
    if (!entry || entry->size != file.size) throw std::runtime_error(file.name + " is no longer in the archive.");
    // Compressed members only read from the start; skip what is already there.
    std::uint64_t skip = offset;
    archive_->extract(
        *entry,
        [&](std::span<const std::uint8_t> chunk) {
          const auto n = std::min<std::uint64_t>(skip, chunk.size());
          skip -= n;
          if (n < chunk.size()) sink(chunk.subspan(n));
        },
        stop);
  }

private:
  std::string picked_, shown_;
  std::shared_ptr<android::Archive> archive_;
  std::shared_ptr<const void> keep_;
};

// An app on a headset.
class DeviceSource final : public Source {
public:
  explicit DeviceSource(android::adb::Client client) : client_(std::move(client)) {}
  std::string spec() const override { return "adb:" + client_.serial(); }
  std::string describe() const override { return "headset " + client_.serial(); }
  std::optional<std::string> sha256(const SourceFile &file, std::stop_token stop) const override {
    return client_.sha256({file.location, file.size}, stop);
  }

protected:
  void read_from(const SourceFile &file, std::uint64_t offset,
                 const std::function<void(std::span<const std::uint8_t>)> &sink,
                 std::stop_token stop) const override {
    client_.pull({file.location, file.size}, sink, stop, offset);
  }

private:
  android::adb::Client client_;
};

// Data files for `package` in a directory listing: a folder named after the
// package (anywhere up to two levels down, the Android/obb layout included),
// else expansion files named for it beside the APK.
template <class Listing>
void add_data(Source &source, const Listing &listing, std::string_view apk_location,
              std::string_view root_name = {}) {
  const auto package = source.manifest.package;
  const auto folder = "/" + package + "/";
  std::set<std::string> names;
  for (auto &[location, size] : listing) {
    const auto slash = "/" + location;
    auto at = slash.rfind(folder);
    // Reopening an APK inside its package-named directory makes that
    // directory the scan root. Keep its loose data, just as a parent pick does.
    const bool package_root = at == std::string::npos && root_name == package;
    if ((at == std::string::npos && !package_root) || location == apk_location) continue;
    auto rest = package_root ? location : slash.substr(at + folder.size());
    if (rest.find('/') != std::string::npos) {
      source.skipped.push_back(package + "/" + rest);
      continue;
    }
    if (!paths::safe_name(rest) || lower(rest) == "plan.json" || lower(rest).ends_with(".part") ||
        !names.insert(lower(rest)).second) {
      source.skipped.push_back(rest);
      continue;
    }
    source.data.push_back({rest, size, location});
  }
  if (!source.data.empty()) return;
  // Expansion files beside the APK: [main|patch].<version>.<package>.obb.
  const auto dir = std::string(apk_location.substr(0, apk_location.rfind('/') + 1));
  for (auto &[location, size] : listing) {
    if (!location.starts_with(dir) || location.find('/', dir.size()) != std::string::npos) continue;
    const auto name = location.substr(dir.size());
    if (lower(name).ends_with("." + lower(package) + ".obb") && names.insert(lower(name)).second)
      source.data.push_back({name, size, location});
  }
}
// Split APKs (split_config.*.apk) belong to their base; Meta builds are a
// single APK, so they are reported and left out.
bool split_apk(std::string_view name) { return lower(std::string(name)).starts_with("split_"); }
}  // namespace

std::uint64_t Source::bytes() const {
  std::uint64_t n = apk.size;
  for (auto &f : data) n += f.size;
  return n;
}
std::uint64_t Source::save_bytes() const {
  std::uint64_t n = 0;
  for (auto &f : saves) n += f.size;
  return n;
}

namespace {
// Every app in a ZIP archive read at `file`.
void open_archive(std::vector<std::unique_ptr<Source>> &out, const fs::path &file, const std::string &picked,
                  const std::string &shown, std::shared_ptr<const void> keep, std::stop_token stop) {
  auto archive = std::make_shared<android::Archive>(file);
  std::vector<std::pair<std::string, std::uint64_t>> listing;
  for (auto &e : archive->entries()) listing.emplace_back(e.name, e.size);
  for (auto &e : archive->entries()) {
    if (!is_apk(paths::from_utf8(e.name)) || std::ranges::count(e.name, '/') > 2) continue;
    const auto base = e.name.substr(e.name.rfind('/') + 1);
    if (split_apk(base)) continue;
    // An APK inside an archive is read in memory for its manifest only.
    android::Manifest manifest;
    try {
      if (e.size > (1ull << 31)) throw std::runtime_error("too large to inspect");
      std::vector<std::uint8_t> bytes;
      bytes.reserve(e.size);
      archive->extract(e, [&](auto chunk) { bytes.insert(bytes.end(), chunk.begin(), chunk.end()); }, stop);
      manifest = android::read_apk(bytes);
    } catch (const std::exception &error) {
      log::warn("import", "Skipped {} in an archive: {}", e.name, error.what());
      continue;
    }
    auto source = std::make_unique<ArchiveSource>(picked, shown, archive, keep);
    source->manifest = manifest;
    source->apk = {base, e.size, e.name};
    add_data(*source, listing, e.name);
    out.push_back(std::move(source));
  }
}

// Every app in picked documents, one address per line in `picks`.
std::vector<std::unique_ptr<Source>> open_documents(std::shared_ptr<const Documents> documents,
                                                    const std::string &picks, std::stop_token stop) {
  std::vector<std::string> addresses;
  for (std::size_t at = 0; at < picks.size();) {
    const auto end = std::min(picks.find('\n', at), picks.size());
    if (end > at) addresses.push_back(picks.substr(at, end - at));
    at = end + 1;
  }
  const auto listing = documents->list(addresses, stop);
  std::vector<std::unique_ptr<Source>> out;
  // One ZIP picked: its apps.
  if (listing.files.size() == 1 && !is_apk(paths::from_utf8(listing.files.front().path)) && listing.root.empty()) {
    const auto &zip = listing.files.front();
    const auto path = documents->open(zip.uri);
    if (!path) throw std::runtime_error("Could not open " + zip.path + ".");
    if (!android::is_archive(*path))
      throw std::runtime_error("Choose an APK with its expansion files, a folder, or a ZIP archive holding an APK "
                               "and its data folder.");
    open_archive(out, *path, picks, zip.path, path, stop);
    if (out.empty()) throw std::runtime_error("No Android app (APK) was found in this archive.");
    return out;
  }
  std::vector<std::pair<std::string, std::uint64_t>> files;
  std::map<std::string, std::string, std::less<>> uris;
  for (const auto &f : listing.files) {
    if (stop.stop_requested()) throw std::runtime_error("Cancelled.");
    files.emplace_back(f.path, f.size);
    uris.emplace(f.path, f.uri);
  }
  for (const auto &[relative, size] : files) {
    if (!is_apk(paths::from_utf8(relative)) || std::ranges::count(relative, '/') > 1) continue;
    const auto name = relative.substr(relative.rfind('/') + 1);
    if (split_apk(name)) continue;
    android::Manifest manifest;
    try {
      const auto path = documents->open(uris.at(relative));
      if (!path) throw std::runtime_error("it could not be opened");
      manifest = android::read_apk(*path);
    } catch (const std::exception &error) {
      log::warn("import", "Skipped {}: {}", name, error.what());
      continue;
    }
    auto source = std::make_unique<DocumentSource>(picks, listing.root.empty() ? name : listing.root, documents);
    source->manifest = manifest;
    source->apk = {name, size, uris.at(relative)};
    add_data(*source, files, relative, listing.root);
    for (auto &d : source->data) d.location = uris.at(d.location);
    out.push_back(std::move(source));
  }
  if (out.empty()) throw std::runtime_error("No Android app (APK) was found in what you picked.");
  return out;
}
}  // namespace

void set_documents(std::shared_ptr<const Documents> value) { documents() = std::move(value); }

std::shared_ptr<const fs::path> open_document(const fs::path &picked) {
  if (const auto docs = documents(); docs && docs->handles(paths::utf8(picked)))
    return docs->open(paths::utf8(picked));
  return std::make_shared<const fs::path>(picked);
}

std::vector<std::unique_ptr<Source>> open_local(const fs::path &picked, std::stop_token stop) {
  if (const auto docs = documents(); docs && docs->handles(paths::utf8(picked)))
    return open_documents(docs, paths::utf8(picked), stop);
  std::vector<std::unique_ptr<Source>> out;
  std::error_code ec;
  if (fs::is_regular_file(picked, ec) && !is_apk(picked)) {
    if (!android::is_archive(picked))
      throw std::runtime_error("Choose an APK, a folder, or a ZIP archive holding an APK and its data folder.");
    open_archive(out, picked, paths::utf8(picked), paths::utf8(picked), {}, stop);
  } else if (fs::is_regular_file(picked, ec) || fs::is_directory(picked, ec)) {
    const bool file = fs::is_regular_file(picked, ec);
    const auto root = file ? picked.parent_path() : picked;
    // Files under the root, up to three levels deep, '/'-separated.
    std::vector<std::pair<std::string, std::uint64_t>> listing;
    auto options = fs::directory_options::skip_permission_denied;
    for (auto it = fs::recursive_directory_iterator(root, options, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (stop.stop_requested()) throw std::runtime_error("Cancelled.");
      if (listing.size() >= kScanLimit) break;
      if (it.depth() >= 3) it.disable_recursion_pending();
      std::error_code entry_ec;
      // Skip the install's own OBB aliases and runtime-generated files.
      if (it->is_directory(entry_ec) &&
          (it->path().filename() == ".obb" || it->path().filename() == game_cache::name))
        it.disable_recursion_pending();
      if (!it->is_regular_file(entry_ec)) continue;
      auto relative = paths::utf8(it->path().lexically_relative(root));
      std::ranges::replace(relative, '\\', '/');
      listing.emplace_back(std::move(relative), it->file_size(entry_ec));
    }
    for (auto &[relative, size] : listing) {
      const auto path = root / paths::from_utf8(relative);
      if (!is_apk(path) || std::ranges::count(relative, '/') > 1) continue;
      if (file && relative != paths::utf8(picked.filename())) continue;
      if (split_apk(paths::utf8(path.filename()))) continue;
      android::Manifest manifest;
      try {
        manifest = android::read_apk(path);
      } catch (const std::exception &error) {
        log::warn("import", "Skipped {}: {}", paths::utf8(path.filename()), error.what());
        if (file) throw;
        continue;
      }
      auto source = std::make_unique<LocalSource>(file ? picked : path);
      source->manifest = manifest;
      source->apk = {paths::utf8(path.filename()), size, paths::utf8(path)};
      add_data(*source, listing, relative, paths::utf8(root.filename()));
      for (auto &d : source->data) d.location = paths::utf8(root / paths::from_utf8(d.location));
      out.push_back(std::move(source));
    }
    if (out.empty())
      throw std::runtime_error(file ? "This APK could not be read." : "No Android app (APK) was found in this folder.");
  } else {
    throw std::runtime_error("The chosen file or folder no longer exists.");
  }
  if (out.empty()) throw std::runtime_error("No Android app (APK) was found in this archive.");
  return out;
}

std::unique_ptr<Source> open_device(const android::adb::Client &client, const android::adb::App &app) {
  auto source = std::make_unique<DeviceSource>(client);
  source->manifest.package = app.package;
  source->manifest.version_code = app.version_code;
  const auto &base = app.apks.front();
  source->apk = {base.path.substr(base.path.rfind('/') + 1), base.size, base.path};
  for (std::size_t i = 1; i < app.apks.size(); ++i)
    source->skipped.push_back(app.apks[i].path.substr(app.apks[i].path.rfind('/') + 1));
  std::vector<std::pair<std::string, std::uint64_t>> listing;
  for (auto &f : app.data) listing.emplace_back(f.path, f.size);
  add_data(*source, listing, base.path);
  // Saves keep their folders; each part must be a valid file name here too.
  const auto external = "/sdcard/Android/data/" + app.package + "/";
  for (auto &f : app.saves) {
    const auto relative = f.path.substr(external.size());
    bool valid = !relative.empty();
    for (std::size_t at = 0; valid && at <= relative.size();) {
      const auto end = std::min(relative.find('/', at), relative.size());
      const auto part = relative.substr(at, end - at);
      valid = paths::safe_name(part) && part != "." && part != "..";
      at = end + 1;
    }
    if (valid) source->saves.push_back({relative, f.size, f.path});
    else source->skipped.push_back("Android/data/" + app.package + "/" + relative);
  }
  return source;
}

std::unique_ptr<Source> reopen(std::string_view spec, std::string_view package, const fs::path &adb,
                               std::stop_token stop) {
  if (spec.starts_with("path:")) {
    for (auto &source : open_local(paths::from_utf8(spec.substr(5)), stop))
      if (source->manifest.package == package) return std::move(source);
    throw std::runtime_error("The import folder no longer holds this game.");
  }
  if (spec.starts_with("adb:")) {
    if (adb.empty()) throw std::runtime_error("Android platform-tools (adb) were not found. Set adb in Settings.");
    android::adb::Client client(adb, std::string(spec.substr(4)));
    auto devices = client.devices(stop);
    auto device = std::ranges::find(devices, client.serial(), &android::adb::Device::serial);
    if (device == devices.end()) throw std::runtime_error("Connect the headset to resume this import.");
    if (!device->ready()) throw std::runtime_error(android::adb::state_message(*device));
    auto app = client.app(package, stop);
    if (!app) throw std::runtime_error("The game is no longer installed on the headset.");
    return open_device(client, *app);
  }
  throw std::runtime_error("Unknown import source.");
}

Plan plan(const meta::Plan &catalog, const Source &source) {
  Plan out{catalog, {}};
  // A catalog can describe just the APK in a folder with thousands of
  // extras. Only index names it claims, including the picked APK's name.
  using Sizes = std::map<std::uint64_t, const SourceFile *>;
  std::unordered_map<std::string, Sizes> claimed;
  std::vector<const Sizes *> requested;
  if (!source.data.empty()) {
    claimed.reserve(catalog.files.size());
    requested.reserve(catalog.files.size());
  }
  std::size_t required = 0;
  for (const auto &f : catalog.files) {
    if (f.base()) ++required;
    if (source.data.empty()) continue;
    // Keep a link per catalog entry so its name only needs folding once.
    // References into an unordered_map survive rehashing.
    requested.push_back(&claimed[lower(f.name)]);
    if (f.kind == "apk") claimed.try_emplace(lower(source.apk.name));
  }
  std::vector<const SourceFile *> extras;
  for (const auto &d : source.data) {
    auto it = claimed.find(lower(d.name));
    if (it == claimed.end())
      extras.push_back(&d);
    else
      it->second.try_emplace(d.size, &d);  // First source at this size wins.
  }
  // Most optional catalog entries may be absent. Allow space for the
  // required steps and local files, bounded by the full plan size.
  out.steps.reserve(std::min(required + source.data.size(), catalog.files.size() + extras.size()));
  for (std::size_t i = 0; i < out.plan.files.size(); ++i) {
    auto &f = out.plan.files[i];
    const SourceFile *from = nullptr;
    if (f.kind == "apk") {
      from = &source.apk;
    } else if (!requested.empty()) {
      const auto &sizes = *requested[i];
      if (auto it = sizes.find(f.size); it != sizes.end()) from = it->second;
    }
    // The source's APK, possibly a modified build, is the one installed.
    if (f.kind == "apk" && f.size != from->size) {
      f.size = from->size;
      f.sha256.clear();
    }
    // Required base files always; other catalog files (languages, owned
    // add-ons) only when the source brings them.
    if (f.base() || (from && f.kind != "apk")) out.steps.push_back({f, from});
  }
  // A size mismatch still claims the name. Append only unlisted files,
  // in source order, after all catalog steps.
  out.plan.files.reserve(catalog.files.size() + extras.size());
  for (const auto *d : extras) {
    meta::File extra{{}, d->name, {}, "asset", d->size};
    extra.required = false;
    out.plan.files.push_back(extra);
    out.steps.push_back({extra, d});
  }
  return out;
}

Plan local_plan(const Source &source, std::string app_id) {
  Plan out;
  auto &p = out.plan;
  p.app_id = app_id.empty() ? source.manifest.package : std::move(app_id);
  p.package = source.manifest.package;
  p.version_code = std::to_string(source.manifest.version_code);
  p.version = source.manifest.version_name.empty() ? p.version_code : source.manifest.version_name;
  p.local = true;
  p.files.reserve(source.data.size() + 1);
  out.steps.reserve(source.data.size() + 1);
  p.files.push_back({{}, p.package + ".apk", {}, "apk", source.apk.size});
  out.steps.push_back({p.files.front(), &source.apk});
  const auto apk_name = lower(p.files.front().name);
  // Unlike a catalog match, a local step uses exact spelling. Preserve
  // source order if a provider supplies more than one file with that name.
  std::unordered_map<std::string_view, std::vector<const SourceFile *>> matches;
  matches.reserve(source.data.size());
  for (const auto &d : source.data) {
    if (lower(d.name) == apk_name) continue;
    matches[d.name].push_back(&d);
    p.files.push_back({{}, d.name, {}, meta::expansion_name(d.name, p.package) ? "obb" : "asset", d.size});
  }
  for (std::size_t i = 1; i < p.files.size(); ++i)
    for (const auto *from : matches.at(p.files[i].name))
      out.steps.push_back({p.files[i], from});
  return out;
}

std::string binary_for(const Json &builds, std::int64_t version_code) {
  for (auto &b : builds)
    if (number(b, "version_code") == std::uint64_t(version_code) && digits(str(b, "id"))) return str(b, "id");
  return {};
}
}  // namespace venture::import
