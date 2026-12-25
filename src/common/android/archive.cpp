#include "common/android/archive.h"

#include <miniz.h>

#include <algorithm>
#include <fstream>
#include <mutex>

namespace venture::android {
struct Archive::State {
  // Sort by name hash then entry position. The position breaks ties in
  // archive order, including duplicate names. Directories have no entry.
  using Key = std::pair<std::uint32_t, mz_uint>;
  std::vector<Key> by_name;
  std::ifstream file;
  std::uint64_t size = 0;
  std::uint64_t next_read = UINT64_MAX;
  mz_zip_archive zip{};
  mutable std::mutex mutex;  // one reader position
  ~State() { mz_zip_reader_end(&zip); }
};
namespace {
std::uint32_t name_hash(std::string_view name) {
  return static_cast<std::uint32_t>(std::hash<std::string_view>{}(name));
}
size_t read_at(void *opaque, mz_uint64 offset, void *buffer, size_t n) {
  auto &state = *static_cast<Archive::State *>(opaque);
  // After a local header, miniz skips the name and extra fields. A short
  // forward skip can use the stream's buffered bytes without another seek.
  if (state.file.good() && offset >= state.next_read && offset - state.next_read <= 256) {
    if (offset != state.next_read) state.file.ignore(std::streamsize(offset - state.next_read));
  } else {
    state.file.clear();
    state.file.seekg(std::streamoff(offset));
  }
  state.file.read(static_cast<char *>(buffer), std::streamsize(n));
  state.next_read = offset + static_cast<std::uint64_t>(state.file.gcount());
  return size_t(state.file.gcount());
}
}  // namespace
Archive::Archive(const fs::path &file) : state_(std::make_unique<State>()) {
  state_->file.open(file, std::ios::binary);
  std::error_code ec;
  state_->size = fs::file_size(file, ec);
  if (!state_->file || ec) throw std::runtime_error("Could not open " + paths::utf8(file.filename()) + ".");
  state_->zip.m_pRead = read_at;
  state_->zip.m_pIO_opaque = state_.get();
  // Extraction uses the original ZIP ordinal. Skip miniz's case-insensitive sort.
  if (!mz_zip_reader_init(&state_->zip, state_->size, MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY))
    throw std::runtime_error(paths::utf8(file.filename()) + " is not a readable ZIP archive.");
  const auto count = mz_zip_reader_get_num_files(&state_->zip);
  state_->by_name.reserve(count);
  for (mz_uint i = 0; i < count; ++i) {
    mz_zip_archive_file_stat stat{};
    if (!mz_zip_reader_file_stat(&state_->zip, i, &stat))
      throw std::runtime_error(paths::utf8(file.filename()) + " has an unreadable entry.");
    if (stat.m_is_directory) continue;
    state_->by_name.emplace_back(name_hash(stat.m_filename), static_cast<mz_uint>(entries_.size()));
    entries_.push_back({stat.m_filename, stat.m_uncomp_size, i});
  }
  std::sort(state_->by_name.begin(), state_->by_name.end());
}
Archive::~Archive() = default;
const Archive::Entry *Archive::find(std::string_view name) const {
  const auto hash = name_hash(name);
  const auto &index = state_->by_name;
  auto it = std::lower_bound(index.begin(), index.end(), State::Key{hash, 0});
  for (; it != index.end() && it->first == hash; ++it) {
    const auto &entry = entries_[it->second];
    if (entry.name == name) return &entry;
  }
  return nullptr;
}
std::vector<std::uint8_t> Archive::read(const Entry &entry, std::uint64_t limit) const {
  if (entry.size > limit) throw std::runtime_error("Archive member " + entry.name + " is too large.");
  std::vector<std::uint8_t> data(entry.size);
  std::lock_guard lock(state_->mutex);
  state_->next_read = UINT64_MAX;
  if (!mz_zip_reader_extract_to_mem(&state_->zip, entry.index, data.data(), data.size(), 0))
    throw std::runtime_error("Could not read " + entry.name + " from the archive.");
  return data;
}
void Archive::extract(const Entry &entry, const std::function<void(std::span<const std::uint8_t>)> &sink,
                      std::stop_token stop) const {
  std::lock_guard lock(state_->mutex);
  state_->next_read = UINT64_MAX;
  auto *it = mz_zip_reader_extract_iter_new(&state_->zip, entry.index, 0);
  if (!it) throw std::runtime_error("Could not read " + entry.name + " from the archive.");
  try {
    // Keep the 1 MiB streaming limit without allocating it for every
    // small member. Even an empty member needs a nonzero read request.
    std::vector<std::uint8_t> buffer(std::clamp<std::uint64_t>(entry.size, 1, 1 << 20));
    for (;;) {
      if (stop.stop_requested()) throw std::runtime_error("Transfer paused.");
      const auto n = mz_zip_reader_extract_iter_read(it, buffer.data(), buffer.size());
      if (!n) break;
      sink({buffer.data(), n});
    }
  } catch (...) {
    mz_zip_reader_extract_iter_free(it);
    throw;
  }
  // Frees the iterator and reports a CRC or size mismatch.
  if (!mz_zip_reader_extract_iter_free(it))
    throw std::runtime_error(entry.name + " in the archive is damaged.");
}
bool is_archive(const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  char magic[4]{};
  in.read(magic, 4);
  return in.gcount() == 4 && magic[0] == 'P' && magic[1] == 'K' && magic[2] == 3 && magic[3] == 4;
}
}  // namespace venture::android
