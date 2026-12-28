#include "android/errors.h"
#include "android/asset_inflater.h"
#include "android/path.h"
#include "android/package_assets.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory_resource>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <span>
#include <unordered_map>
#include <zlib.h>

#include "common/file_ops.h"
#include "common/log.h"
#include "common/paths.h"
#ifdef _WIN32
#include "common/platform/win32/native_path.h"
#endif

namespace venture::android {
namespace {
// ZIP APPNOTE 6.3.10 sections 4.3 / 4.5.3: central sizes and offsets are
// authoritative, including entries whose local header uses a data descriptor.
std::uint16_t u16(const unsigned char* p) { return p[0] | (std::uint16_t(p[1]) << 8); }
std::uint32_t u32(const unsigned char* p) { return u16(p) | (std::uint32_t(u16(p + 2)) << 16); }
std::uint64_t u64(const unsigned char* p) { return u32(p) | (std::uint64_t(u32(p + 4)) << 32); }
bool range(std::uint64_t off, std::uint64_t size, std::uint64_t end) {
  return off <= end && size <= end - off;
}
constexpr std::size_t local_header_size = 30;
struct ZipCatalog;
struct Record {
  // One stable string backs both index keys. The unqualified archive
  // path is the last name_length bytes, even when the file is in an OBB.
  std::string_view key;
  std::string_view name() const { return key.substr(key.size() - name_length); }
  std::uint64_t size = 0;
  const ZipCatalog* catalog = nullptr;
  std::uint64_t packed = 0;
  std::uint64_t local = 0;
  mutable std::atomic<std::uint64_t> payload{0};
  std::uint32_t crc = 0;
  std::uint16_t method = 0, name_length = 0;
  bool encrypted = false;
};
struct ArchiveFile {
  explicit ArchiveFile(const std::string& name) : path(name), mapped(host_path(path)) {}
  std::string path;
  // The index and its open streams share a read-only view of this mount.
  // Pages are fetched on demand, even for large expansion files.
  MappedFile mapped;
  std::uint64_t central_offset = 0;
};
struct ZipCatalog {
  // Own the names even on buffered mounts. The index shares immutable
  // catalogs, while open streams only need to retain their own file.
  std::shared_ptr<const ArchiveFile> file;
  std::pmr::monotonic_buffer_resource names;
  std::vector<Record> records;
  bool qualified = false;
};
// Unmappable archives keep independent buffered positions per stream.
class ArchiveReader {
 public:
  explicit ArchiveReader(const ArchiveFile& archive) : mapped_(archive.mapped) {
    if (!mapped_.data())
      file_ = std::make_unique<std::ifstream>(host_path(archive.path), std::ios::binary | std::ios::ate);
  }
  bool valid() const { return !file_ || file_->good(); }
  std::uint64_t size() const {
    if (!file_) return mapped_.size();
    auto end = file_->tellg();
    return end < 0 ? 0 : static_cast<std::uint64_t>(end);
  }
  bool read_at(std::uint64_t offset, void* out, std::uint64_t count) {
    if (!file_) {
      if (!range(offset, count, mapped_.size())) return false;
      if (count) std::memcpy(out, mapped_.data() + offset, static_cast<std::size_t>(count));
      return true;
    }
    if (offset > INT64_MAX || count > INT64_MAX) return false;
    auto& file = *file_;
    if (!file || cursor_ != offset) {
      auto skip = offset > cursor_ ? static_cast<std::streamsize>(offset - cursor_) : 0;
      if (file && skip && skip <= file.rdbuf()->in_avail()) {
        file.ignore(skip);
      } else {
        file.clear();
        file.seekg(static_cast<std::streamoff>(offset));
      }
    }
    if (count) file.read(static_cast<char*>(out), static_cast<std::streamsize>(count));
    cursor_ = file ? offset + count : UINT64_MAX;
    return bool(file);
  }

 private:
  const MappedFile& mapped_;
  std::unique_ptr<std::ifstream> file_;
  std::uint64_t cursor_ = UINT64_MAX;
};
struct Index {
  // Catalogs own all records and names, including keys in the directory
  // index. A late OBB can reuse them without copying their contents.
  std::vector<std::shared_ptr<const ZipCatalog>> archives;
  // Store keys in archive order. One-based links let lookups follow a
  // bucket without allocating a map node for every member. Zero ends a chain.
  struct Entry {
    std::string_view name;
    const Record* record;
    std::size_t next;
  };
  std::vector<Entry> entries;
  std::vector<std::size_t> heads;
  Index() = default;
  Index(const Index& other)
      : archives(other.archives), entries(other.entries), heads(other.heads), extraction(other.extraction) {}
  void reserve(std::size_t size) {
    if (size <= heads.size()) return;
    entries.reserve(size);
    heads.assign(std::bit_ceil(size), 0);
    for (std::size_t i = 0; i < entries.size(); ++i) {
      auto& head = heads[bucket(entries[i].name)];
      entries[i].next = head;
      head = i + 1;
    }
  }
  std::size_t bucket(std::string_view name) const {
    return std::hash<std::string_view>{}(name) & (heads.size() - 1);
  }
  const Entry* find(std::string_view name, std::size_t head) const {
    for (auto i = head; i; i = entries[i - 1].next)
      if (entries[i - 1].name == name) return &entries[i - 1];
    return nullptr;
  }
  // Each immediate child records whether it also names a file. Directory
  // enumeration can then use only the central directory, even for AAssetDir.
  using Children = std::vector<std::pair<std::string_view, bool>>;
  struct Directory {
    mutable std::once_flag sorted;
    mutable Children children;
  };
  using Directories = std::unordered_map<std::string_view, Directory>;
  Directories directories;
  std::vector<const Record*> extraction;
  std::string extraction_manifest;
};
std::shared_mutex index_mutex;
std::shared_ptr<const Index> current_index = std::make_shared<Index>();

std::shared_ptr<const Record> lookup(std::string_view name) {
  std::shared_lock lock(index_mutex);
  const auto& heads = current_index->heads;
  if (heads.empty() || name.ends_with('/')) return {};
  auto head = heads[current_index->bucket(name)];
  auto* entry = current_index->find(name, head);
  return entry ? std::shared_ptr<const Record>(current_index, entry->record) : nullptr;
}
void insert(Index& index, std::string_view name, const Record* record) {
  auto& head = index.heads[index.bucket(name)];
  if (index.find(name, head)) return;
  index.entries.push_back({name, record, head});
  head = index.entries.size();
  if (name.back() == '/') return;
  constexpr std::string_view prefix = "assets/bin/Data/Managed/";
  if (name.starts_with(prefix)) {
    auto relative = name.substr(prefix.size());
    if (relative.starts_with("Metadata/") || relative.starts_with("Resources/"))
      index.extraction.push_back(record);
  }
}
void sort_directory(Index::Children& children) {
  // A name can refer to both a file and a directory. Keep the file flag
  // when coalescing. Many archives are already in strictly increasing order.
  if (std::adjacent_find(children.begin(), children.end(), [](const auto& a, const auto& b) {
        return a.first >= b.first;
      }) == children.end())
    return;
  auto precedes = [](const auto& a, const auto& b) {
    return a.first == b.first ? a.second > b.second : a.first < b.first;
  };
  std::sort(children.begin(), children.end(), precedes);
  auto end = std::unique(children.begin(), children.end(),
                         [](const auto& a, const auto& b) { return a.first == b.first; });
  children.erase(end, children.end());
}
void finish_inventory(Index& index) {
  // Adjacent entries usually share a parent. Only a new directory needs
  // links to its ancestors, which already know about the other siblings.
  std::string_view previous;
  Index::Directory* siblings = nullptr;
  for (const auto& entry : index.entries) {
    auto name = entry.name;
    bool file = name.back() != '/';
    if (!file) name.remove_suffix(1);
    while (!name.empty()) {
      auto slash = name.rfind('/');
      auto parent = slash == name.npos ? std::string_view{} : name.substr(0, slash);
      auto child = name.substr(slash == name.npos ? 0 : slash + 1);
      bool added = false;
      if (!siblings || parent != previous) {
        auto [it, fresh] = index.directories.try_emplace(parent);
        previous = parent;
        siblings = &it->second;
        added = fresh;
      }
      siblings->children.emplace_back(child, file);
      if (slash == 0) siblings->children.emplace_back(std::string_view{}, false);
      if (!added) break;
      name = parent;
      file = false;
    }
  }
  std::sort(index.extraction.begin(), index.extraction.end(), [](const auto& a, const auto& b) {
    return a->name() < b->name();
  });
  index.extraction_manifest = "venture-il2cpp-extraction-v1\n";
  for (const auto& record : index.extraction)
    index.extraction_manifest += std::string(record->name()) + " " + std::to_string(record->size) + " " +
                                 std::to_string(record->crc) + "\n";
}
// Validate one archive before adding any of its names. A rejected OBB may
// contain valid records before the bad one. Staging those records avoids
// copying the APK and every earlier expansion just to be able to roll back.
using ZipRecords = std::shared_ptr<const ZipCatalog>;
bool read_zip(ZipRecords& records, const std::string& path, std::string_view prefix = {}) {
  records.reset();
  auto archive = std::make_shared<ArchiveFile>(path);
  ArchiveReader file(*archive);
  auto file_size = file.size();
  if (file_size < 22) return false;
  const auto tail_size = static_cast<std::size_t>(std::min<std::uint64_t>(file_size, 65557));
  std::vector<unsigned char> tail_copy;
  std::span<const unsigned char> tail;
  if (archive->mapped.data()) {
    tail = {archive->mapped.data() + (file_size - tail_size), tail_size};
  } else {
    tail_copy.resize(tail_size);
    if (!file.read_at(file_size - tail_size, tail_copy.data(), tail_size)) return false;
    tail = tail_copy;
  }
  std::size_t end = tail.size() - 22;
  while (u32(tail.data() + end) != 0x06054b50 || end + 22 + u16(tail.data() + end + 20) != tail.size()) {
    if (!end) return false;
    --end;
  }
  const auto* eocd = tail.data() + end;
  if (u16(eocd + 4) || u16(eocd + 6)) return false;  // split archives unsupported
  std::uint64_t count = u16(eocd + 10), bytes = u32(eocd + 12), offset = u32(eocd + 16);
  std::uint64_t end_offset = file_size - tail.size() + end;
  if (count == 0xffff || bytes == 0xffffffff || offset == 0xffffffff) {
    std::array<unsigned char, 20> locator{};
    std::array<unsigned char, 56> zip64{};
    if (end_offset < 20 || !file.read_at(end_offset - 20, locator.data(), locator.size()) ||
        u32(locator.data()) != 0x07064b50 || u32(locator.data() + 4) || u32(locator.data() + 16) != 1)
      return false;
    auto zip64_offset = u64(locator.data() + 8);
    if (!range(zip64_offset, 56, end_offset - 20) ||
        !file.read_at(zip64_offset, zip64.data(), zip64.size()) || u32(zip64.data()) != 0x06064b50 ||
        u64(zip64.data() + 4) < 44 || u32(zip64.data() + 16) || u32(zip64.data() + 20) ||
        u64(zip64.data() + 24) != u64(zip64.data() + 32))
      return false;
    count = u64(zip64.data() + 32);
    bytes = u64(zip64.data() + 40);
    offset = u64(zip64.data() + 48);
    end_offset = zip64_offset;
  } else if (u16(eocd + 8) != count)
    return false;
  if (!range(offset, bytes, end_offset) || count > bytes / 46 || bytes > SIZE_MAX) return false;
  archive->central_offset = offset;
  auto catalog = std::make_shared<ZipCatalog>();
  catalog->file = archive;
  catalog->qualified = !prefix.empty();
  std::vector<unsigned char> copy;
  const unsigned char* central = archive->mapped.data();
  if (central) {
    central += offset;
  } else {
    copy.resize(static_cast<std::size_t>(bytes));
    if (!file.read_at(offset, copy.data(), bytes)) return false;
    central = copy.data();
  }
  catalog->records = std::vector<Record>(static_cast<std::size_t>(count));
  std::size_t pos = 0;
  for (std::uint64_t i = 0; i < count; ++i) {
    if (!range(pos, 46, bytes)) return false;
    auto* p = central + pos;
    if (u32(p) != 0x02014b50) return false;
    auto name_len = u16(p + 28), extra_len = u16(p + 30), comment_len = u16(p + 32);
    auto size = std::uint64_t(46) + name_len + extra_len + comment_len;
    if (!range(pos, size, bytes)) return false;
    auto* record = &catalog->records[i];
    record->name_length = name_len;
    auto* key = static_cast<char*>(catalog->names.allocate(prefix.size() + name_len, 1));
    if (!prefix.empty()) std::memcpy(key, prefix.data(), prefix.size());
    std::memcpy(key + prefix.size(), p + 46, name_len);
    record->key = std::string_view(key, prefix.size() + name_len);
    if (record->name().find('\0') != std::string_view::npos) return false;
    record->method = u16(p + 10);
    record->crc = u32(p + 16);
    record->packed = u32(p + 20);
    record->size = u32(p + 24);
    record->catalog = catalog.get();
    std::uint64_t local = u32(p + 42), disk = u16(p + 34);
    bool needs64 = record->packed == 0xffffffff || record->size == 0xffffffff || local == 0xffffffff ||
                   disk == 0xffff;
    bool has64 = false;
    std::size_t ex = 46 + name_len, ex_end = ex + extra_len;
    while (ex < ex_end) {
      if (ex_end - ex < 4) return false;
      auto tag = u16(p + ex), len = u16(p + ex + 2);
      ex += 4;
      if (len > ex_end - ex) return false;
      if (tag == 1) {
        auto cursor = ex;
        auto take = [&](std::uint64_t& field, std::uint64_t sentinel, std::size_t width) {
          if (field != sentinel) return true;
          if (ex + len - cursor < width) return false;
          field = width == 8 ? u64(p + cursor) : u32(p + cursor);
          cursor += width;
          return true;
        };
        if (!take(record->size, 0xffffffff, 8) || !take(record->packed, 0xffffffff, 8) ||
            !take(local, 0xffffffff, 8) || !take(disk, 0xffff, 4))
          return false;
        has64 = true;
      }
      ex += len;
    }
    if ((needs64 && !has64) || disk || record->size > INT64_MAX) return false;
    // Check the minimum extent now. The local name and extra lengths can
    // differ from the central lengths, so resolve them on first access.
    if (!range(local, local_header_size, offset) || !range(local + local_header_size, record->packed, offset))
      return false;
    record->local = local;
    record->encrypted = (u16(p + 8) & (1 | 64)) != 0;
    if (!record->encrypted && record->method == 0 && record->packed != record->size) return false;
    pos += static_cast<std::size_t>(size);
  }
  records = std::move(catalog);
  return true;
}

void add_archive(Index& result, const ZipRecords& records) {
  const auto count = records->records.size();
  result.reserve(result.entries.size() + (records->qualified ? 2 * count : count));
  auto old_size = result.entries.size();
  for (const auto& item : records->records) {
    if (!item.name_length) continue;
    insert(result, item.name(), &item);
    if (records->qualified) insert(result, item.key, &item);
  }
  if (result.entries.size() != old_size) result.archives.push_back(records);
}

// A payload always follows a local header, so zero means unresolved. Racing
// readers have separate file positions and share only the checked scalar.
std::uint64_t resolve_payload(const Record& record, ArchiveReader& file) {
  std::array<unsigned char, local_header_size> header{};
  if (!file.read_at(record.local, header.data(), header.size()) ||
      u32(header.data()) != 0x04034b50 || u16(header.data() + 8) != record.method)
    return 0;
  auto offset = record.local + header.size() + u16(header.data() + 26) + u16(header.data() + 28);
  if (!range(offset, record.packed, record.catalog->file->central_offset)) return 0;
  record.payload.store(offset, std::memory_order_relaxed);
  return offset;
}

// Repeated backward seeks on a compressed asset otherwise inflate the same
// bytes from the beginning every time. Retain only the prefix actually read.
// The optional cache is bounded across concurrent streams and old mounts.
constexpr std::uint64_t replay_limit = 64ull << 20;
constexpr std::uint64_t replay_budget = 2 * replay_limit;
std::atomic<std::uint64_t> replay_reserved{0};

using detail::AssetInflater;
struct ProbeInflater final : AssetInflater {
  z_stream stream{};
  ~ProbeInflater() override {
    if (stream.state) inflateEnd(&stream);
  }
  std::unique_ptr<AssetInflater> snapshot() override { return detail::copy_inflater(*this, inflateCopy); }
  Step decode(std::span<std::uint8_t> output) override {
    stream.next_in = const_cast<Bytef*>(input.data());
    stream.avail_in = static_cast<std::uint32_t>(input.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<std::uint32_t>(output.size());
    const int status = inflate(&stream, Z_NO_FLUSH);
    input = input.last(stream.avail_in);
    const auto count = static_cast<std::uint32_t>(output.size()) - stream.avail_out;
    if (count) crc = static_cast<std::uint32_t>(crc32(crc, output.data(), count));
    return {status == Z_OK ? Status::progress : status == Z_STREAM_END ? Status::end : Status::error, count};
  }
};

std::unique_ptr<AssetInflater> begin_inflate(bool bulk) {
  if (bulk) {
    if (auto decoder = detail::bulk_asset_inflater()) return decoder;
  }
  std::unique_ptr<ProbeInflater> decoder(new (std::nothrow) ProbeInflater);
  if (!decoder || inflateInit2(&decoder->stream, -MAX_WBITS) != Z_OK) return {};
  return decoder;
}
// A large deflated entry cannot use the full replay buffer. After the
// first rewind, retain at most 31 independent decoder states at evenly
// spaced offsets. Charge 56 KiB per slot for a 32 KiB history window,
// decoder state and index storage, using the same process-wide budget.
struct SeekIndex {
  static constexpr std::size_t slots = 32;
  // A larger discard buffer reduces history copies during a long seek.
  std::array<unsigned char, 256 * 1024> buffer;
  static constexpr std::uint64_t charge = slots * (56 * 1024) + sizeof(buffer);
  struct Point {
    std::unique_ptr<AssetInflater> decoder;
    std::uint64_t packed = 0;
  };
  std::array<Point, slots> points{};
  // Strictly larger than length/slots, so even an EOF seek fits.
  static constexpr std::uint64_t spacing(std::uint64_t length) { return (length / slots / 65536 + 1) * 65536; }
  explicit SeekIndex(std::uint64_t length) : stride(spacing(length)) {}
  const std::uint64_t stride;
};
class ZipStream : public AssetStream {
 public:
  explicit ZipStream(const Record& record)
      : archive_(record.catalog->file), file_(*archive_), size_(record.size), packed_(record.packed),
        expected_crc_(record.crc), compressed_(record.method != 0),
        name_(compressed_ ? record.name() : std::string_view{}) {
    if (!file_.valid()) return;
    offset_ = record.payload.load(std::memory_order_relaxed);
    if (!offset_) offset_ = resolve_payload(record, file_);
    if (compressed_ && !archive_->mapped.data())
      input_ = std::make_unique_for_overwrite<InputBuffer>();
  }
  ~ZipStream() override {
    if (replay_) replay_reserved.fetch_sub(length(), std::memory_order_relaxed);
    if (checkpoints_) {
      checkpoints_.reset();
      replay_reserved.fetch_sub(SeekIndex::charge, std::memory_order_relaxed);
    }
  }
  bool valid() const { return offset_ != 0; }
  std::uint64_t length() const final { return size_; }
  bool file_range(std::string* path, std::uint64_t* offset) const override {
    if (compressed_ || !path || !offset) return false;
    *path = archive_->path;
    *offset = offset_;
    return true;
  }
  std::int64_t read(void* out, std::uint64_t size) override {
    if (!out && size) return -err::fault;
    if (failed_) return -err::io;
    size = std::min(size, length() - position_);
    if (!size) return 0;
    if (!compressed_) {
      if (!file_.read_at(offset_ + position_, out, size)) return -err::io;
    } else if (replay_) {
      if (!advance(position_ + size)) return -err::io;
      std::memcpy(out, replay_.get() + position_, static_cast<std::size_t>(size));
    } else {
      auto n = read_deflated(static_cast<unsigned char*>(out), size);
      if (n < 0) return n;
    }
    position_ += size;
    return static_cast<std::int64_t>(size);
  }
  std::int64_t read_window(void* out, std::uint64_t requested, std::uint64_t capacity) override {
    if (requested >= capacity || !requested) return ZipStream::read(out, std::min(requested, capacity));
    if (!compressed_) {
      const auto n = ZipStream::read(out, capacity);
      if (n >= 0) return n;
      // A buffered file can be shorter than it was at mount.
      return ZipStream::read(out, requested);
    }
    // Request only what the caller needs. Return any extra bytes that
    // native read-ahead or a previous seek has already decoded successfully.
    const auto n = ZipStream::read(out, requested);
    if (n <= 0 || position_ == inflated_) return n;
    const auto extra = std::min(capacity - requested, inflated_ - position_);
    const auto more = ZipStream::read(static_cast<unsigned char*>(out) + n, extra);
    return more < 0 ? more : n + more;
  }
  std::int64_t seek(std::int64_t offset, int whence) override {
    std::int64_t base = whence == 0   ? 0
                        : whence == 1 ? static_cast<std::int64_t>(position_)
                        : whence == 2 ? static_cast<std::int64_t>(length())
                                      : -1;
    if (base < 0 || offset < -base || offset > static_cast<std::int64_t>(length()) - base)
      return -err::invalid;
    auto target = static_cast<std::uint64_t>(base + offset);
    if (!compressed_) {
      position_ = target;
      return static_cast<std::int64_t>(target);
    }
    if (failed_) return -err::io;
    if (target == position_) return static_cast<std::int64_t>(target);
    if (target < inflated_ - buffered_ && !replay_) rewind_to_start(target);
    if (!advance(target)) return -err::io;
    position_ = target;
    return static_cast<std::int64_t>(target);
  }

 private:
  // Don't inflate ahead for a header probe or bulk transfer. A sequence
  // of small reads can share one zlib call and one CRC update per window.
  static constexpr std::size_t window_size = 16384;
  std::uint64_t window_bytes(std::uint64_t need) const {
    if (!read_ahead_ || !inflated_ || need >= 256 || need >= length() - inflated_) return 0;
    // The last byte and its checksum belong to the final read.
    return std::min<std::uint64_t>(window_size, length() - inflated_ - 1);
  }
  std::int64_t read_deflated(unsigned char* out, std::uint64_t size) {
    auto cached = std::min(size, inflated_ - position_);
    if (cached) {
      auto offset = position_ - (inflated_ - buffered_);
      std::memcpy(out, window_.get() + offset, static_cast<std::size_t>(cached));
      if (cached == size) return static_cast<std::int64_t>(size);
    }
    auto need = size - cached;
    buffered_ = 0;
    if (auto count = window_bytes(need)) {
      if (!window_) window_.reset(new (std::nothrow) unsigned char[window_size]);
      if (window_) {
        auto start = inflated_;
        if (inflate_bytes(window_.get(), count, true) > 0) {
          buffered_ = count;
          std::memcpy(out + cached, window_.get(), static_cast<std::size_t>(need));
          return static_cast<std::int64_t>(size);
        }
        // A damaged later block must not break an earlier valid read.
        read_ahead_ = false;
        restart();
        if (!advance(start)) return -err::io;
      }
    }
    return inflate_bytes(out + cached, need);
  }
  void rewind_to_start(std::uint64_t target) {
    // Don't allocate for a single rewind to read the whole file (getBuffer).
    if (length() <= replay_limit && (target || repeated_) && repeated_ + position_ >= length() / 4) {
      auto used = replay_reserved.fetch_add(length(), std::memory_order_relaxed);
      if (used <= replay_budget - length())
        replay_.reset(new (std::nothrow) unsigned char[static_cast<std::size_t>(length())]);
      if (!replay_) replay_reserved.fetch_sub(length(), std::memory_order_relaxed);
    }
    repeated_ = std::min(length(), repeated_ + position_);
    restart();
  }
  void restart() {
    decoder_.reset();
    inflated_ = packed_position_ = buffered_ = 0;
  }
  // Use the nearest earlier snapshot, including on a forward seek after a
  // rewind. Keep the current decoder on an allocation failure.
  void restore_checkpoint(std::uint64_t target) {
    const auto step = checkpoints_->stride;
    for (auto i = target / step; i > inflated_ / step; --i) {
      const auto& point = checkpoints_->points[i];
      if (!point.decoder) continue;
      if (auto saved = point.decoder->snapshot()) {
        decoder_ = std::move(saved);
        inflated_ = i * step;
        packed_position_ = point.packed;
      }
      return;
    }
  }
  bool advance(std::uint64_t target) {
    if (target <= inflated_) return true;
    buffered_ = 0;
    if (replay_) {
      // After a rewind, the retained prefix doubles as the read window.
      if (auto count = window_bytes(target - inflated_)) {
        if (inflate_bytes(replay_.get() + inflated_, count, true) > 0) return true;
        read_ahead_ = false;
        restart();
      }
      return inflate_bytes(replay_.get() + inflated_, target - inflated_) > 0;
    }
    // A header probe or a single rewind for getBuffer needs no index.
    // Wait until a seek actually crosses a checkpoint after a rewind.
    if (repeated_ && length() > replay_limit && !checkpoints_) {
      const auto step = SeekIndex::spacing(length());
      if (target / step > inflated_ / step) {
        const auto used = replay_reserved.fetch_add(SeekIndex::charge, std::memory_order_relaxed);
        if (used <= replay_budget - SeekIndex::charge)
          checkpoints_.reset(new (std::nothrow) SeekIndex(length()));
        if (!checkpoints_) replay_reserved.fetch_sub(SeekIndex::charge, std::memory_order_relaxed);
      }
    }
    if (checkpoints_) restore_checkpoint(target);
    std::array<unsigned char, 65536> scratch;
    std::span<unsigned char> discard = checkpoints_ ? std::span<unsigned char>(checkpoints_->buffer)
                                                    : std::span<unsigned char>(scratch);
    while (inflated_ < target) {
      auto size = std::min<std::uint64_t>(target - inflated_, discard.size());
      if (checkpoints_) size = std::min(size, checkpoints_->stride - inflated_ % checkpoints_->stride);
      if (inflate_bytes(discard.data(), size) <= 0) return false;
      if (checkpoints_ && decoder_ && inflated_ % checkpoints_->stride == 0) {
        auto& point = checkpoints_->points[inflated_ / checkpoints_->stride];
        if (!point.decoder) {
          point.packed = packed_position_ - decoder_->input.size();
          point.decoder = decoder_->snapshot();
        }
      }
    }
    return true;
  }
  std::int64_t inflate_bytes(void* out, std::uint64_t size, bool speculative = false) {
    // A small initial probe may turn into a stream. Replay just that prefix
    // once to get the faster inflater, rebuilding its checksum from byte zero.
    constexpr std::size_t probe_limit = 1024;
    if (size >= 16384 && inflated_ && inflated_ < probe_limit && packed_ < size_) {
      if (auto bulk = detail::bulk_asset_inflater()) {
        const auto prefix = inflated_;
        restart();
        decoder_ = std::move(bulk);
        std::array<unsigned char, probe_limit> discard;
        const auto n = inflate_chunk(discard.data(), prefix, speculative);
        if (n < 0) return n;
      }
    }
    if (!decoder_) decoder_ = begin_inflate(size >= probe_limit || packed_ >= size_);
    if (!decoder_) {
      // A rewind may already have dropped the bytes at the old cursor.
      // Never let a subsequent read mistake that gap for buffered data.
      failed_ = true;
      return -err::no_memory;
    }
    return inflate_chunk(out, size, speculative);
  }
  std::int64_t inflate_chunk(void* out, std::uint64_t size, bool speculative) {
    auto& in = decoder_->input;
    std::uint64_t produced = 0;
    for (;;) {
      if (in.empty() && packed_position_ < packed_) {
        const auto limit = input_ ? sizeof(InputBuffer) : (1u << 30);
        const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(limit, packed_ - packed_position_));
        if (input_) {
          if (!file_.read_at(offset_ + packed_position_, input_->data(), n)) break;
          in = {input_->data(), n};
        } else {
          // resolve_payload checked the complete packed range.
          in = {archive_->mapped.data() + offset_ + packed_position_, n};
        }
        packed_position_ += n;
      }
      // The end marker can straddle an input refill. Continue through the
      // normal refill path but never write past the declared output size.
      const bool finishing = inflated_ == length();
      std::uint8_t extra;
      const auto chunk = static_cast<std::size_t>(std::min<std::uint64_t>(size - produced, 1u << 30));
      const auto before = in.size();
      const auto output = finishing ? std::span(&extra, 1)
                                    : std::span(static_cast<std::uint8_t*>(out) + produced, chunk);
      const auto [status, n] = decoder_->decode(output);
      if (finishing && n) break;
      produced += n;
      inflated_ += n;
      if (status == AssetInflater::Status::end) {
        if (inflated_ != length() || decoder_->crc != expected_crc_ || packed_position_ - in.size() != packed_)
          break;
        decoder_.reset();
        return static_cast<std::int64_t>(produced);
      }
      if (status != AssetInflater::Status::progress || (!n && before == in.size())) break;
      if (produced == size && inflated_ != length()) return static_cast<std::int64_t>(produced);
    }
    if (speculative) return -err::io;
    failed_ = true;
    log::error("assets", "Invalid or truncated deflated entry: {}", name_);
    return -err::io;
  }
  // A surviving stream keeps its mapped file, never the entire old index.
  std::shared_ptr<const ArchiveFile> archive_;
  ArchiveReader file_;
  std::uint64_t size_, packed_;
  std::uint32_t expected_crc_;
  bool compressed_;
  std::string name_;
  std::uint64_t offset_ = 0;
  std::uint64_t position_ = 0, inflated_ = 0, packed_position_ = 0;
  std::uint64_t repeated_ = 0;
  std::unique_ptr<unsigned char[]> replay_;
  std::unique_ptr<SeekIndex> checkpoints_;
  std::unique_ptr<unsigned char[]> window_;
  std::uint64_t buffered_ = 0;
  std::unique_ptr<AssetInflater> decoder_;
  // Stored assets never inflate and need no scratch buffer.
  using InputBuffer = std::array<unsigned char, 65536>;
  std::unique_ptr<InputBuffer> input_;
  bool read_ahead_ = true;
  bool failed_ = false;
};

// AAsset already holds one lock around cursor operations and the transition
// to a materialized buffer. Other callers get a self-synchronizing stream.
class SharedZipStream final : public ZipStream {
 public:
  using ZipStream::ZipStream;
  std::int64_t read(void* out, std::uint64_t size) override {
    std::lock_guard lock(mutex_);
    return ZipStream::read(out, size);
  }
  std::int64_t read_window(void* out, std::uint64_t requested, std::uint64_t capacity) override {
    std::lock_guard lock(mutex_);
    return ZipStream::read_window(out, requested, capacity);
  }
  std::int64_t seek(std::int64_t offset, int whence) override {
    std::lock_guard lock(mutex_);
    return ZipStream::seek(offset, whence);
  }

 private:
  std::mutex mutex_;
};
}  // namespace

namespace {
std::filesystem::path io_path(const std::filesystem::path& path) {
#ifdef _WIN32
  return std::filesystem::path(platform::native_path(path));
#else
  return path;
#endif
}
}
bool extract_asset_atomic(AssetStream& stream, const std::filesystem::path& destination) {
  try {
    auto temporary = destination;
    temporary += ".venture-part";
    std::filesystem::create_directories(io_path(destination.parent_path()));
    {
      std::ofstream out(io_path(temporary), std::ios::binary | std::ios::trunc);
      if (!out || stream.seek(0, 0) != 0) return false;
      std::array<char, 65536> bytes;
      std::uint64_t written = 0;
      while (written < stream.length()) {
        const auto count = std::min<std::uint64_t>(bytes.size(), stream.length() - written);
        auto n = stream.read(bytes.data(), count);
        if (n <= 0 || static_cast<std::uint64_t>(n) > count) return false;
        out.write(bytes.data(), n);
        if (!out) return false;
        written += n;
      }
      out.flush();
      if (!out) return false;
      out.close();
      if (!out) return false;
    }
    flush_file(temporary);
    paths::replace_file(temporary, destination);
    flush_directory(destination.parent_path());
    return true;
  } catch (const std::exception& e) {
    log::error("assets", "Atomic extraction failed: {}", e.what());
    return false;
  }
}

bool PackageAssets::prepare_unity_extraction(const std::filesystem::path& external_files) const {
  constexpr std::string_view prefix = "assets/bin/Data/Managed/";
  struct Copy { std::string asset; std::filesystem::path destination; std::uint64_t size; bool invalid; };
  std::vector<Copy> copies;
  std::string manifest;
  {
    std::shared_lock lock(index_mutex);
    // Only the engine's packaged extraction directories. No package identity
    // or title-specific paths participate in this check.
    manifest = current_index->extraction_manifest;
    for (const auto& record : current_index->extraction) {
      const auto name = record->name();
      auto relative = name.substr(prefix.size());
      if (!relative.starts_with("Metadata/") && !relative.starts_with("Resources/")) continue;
      auto child = host_path(relative);
      if (child.is_absolute()) return false;
      for (const auto& component : child)
        if (component == "..") return false;
      copies.push_back({std::string(name), external_files / "il2cpp" / child, record->size, false});
    }
  }
  if (copies.empty()) return true;
  try {
    const auto root = external_files / "il2cpp";
    const auto marker = root / ".venture-complete";
    bool complete = true;
    for (auto& copy : copies) {
      std::error_code ec;
      auto size = std::filesystem::file_size(io_path(copy.destination), ec);
      copy.invalid = ec || size != copy.size;
      if (copy.invalid) complete = false;
    }
    bool marked = false;
    try { marked = paths::read(marker, manifest.size()) == manifest; } catch (const std::exception&) {}
    if (complete && marked) return true;
    const bool changed = !marked && std::filesystem::exists(io_path(marker));
    // A legacy cache with matching sizes is already complete. Adopt it without
    // rewriting or flushing data files. An existing, mismatched manifest means
    // the packaged bytes changed, even if their lengths did not.
    if (!complete || changed)
      std::filesystem::remove(io_path(root / "unity.ver"));
    for (const auto& copy : copies) {
      if (!changed && !copy.invalid) continue;
      auto stream = open(copy.asset);
      if (!stream || !extract_asset_atomic(*stream, copy.destination)) return false;
    }
    paths::atomic_write(marker, manifest);
    if (!complete || changed) {
      flush_file(marker);
      flush_directory(root);
    }
    return true;
  } catch (const std::exception& e) {
    log::error("assets", "Cannot prepare IL2CPP extraction: {}", e.what());
    return false;
  }
}

PackageAssets& PackageAssets::get() {
  static PackageAssets assets;
  return assets;
}
bool PackageAssets::open_apk(const std::string& path) {
  try {
    auto next = std::make_shared<Index>();
    ZipRecords records;
    if (!read_zip(records, path)) {
      log::error("assets", "APK ZIP index rejected: {}", path);
      return false;
    }
    add_archive(*next, records);
    std::vector<std::filesystem::path> obbs;
    std::error_code ec;
    auto parent = host_path(path).parent_path();
    if (parent.empty()) parent = ".";
    for (const auto& item : std::filesystem::directory_iterator(parent, ec)) {
      if (item.path().extension() != ".obb") continue;
      const auto name = paths::utf8(item.path().filename());
      if (name.starts_with("main.") || name.starts_with("patch.")) obbs.push_back(item.path());
    }
    std::sort(obbs.begin(), obbs.end());
    for (auto& obb : obbs) {
      if (!read_zip(records, paths::utf8(obb), paths::utf8(obb.filename()) + '/')) {
        log::warn("assets", "OBB is not a supported ZIP: {}", paths::utf8(obb.filename()));
        // UE4 expansion files may use other formats; the VFS still exposes the
        // original file. Never report those files as mounted ZIP assets.
      } else {
        add_archive(*next, records);
      }
    }
    finish_inventory(*next);
    std::shared_ptr<const Index> published = std::move(next);
    std::unique_lock lock(index_mutex);
    current_index.swap(published);  // Release the previous index outside the lock.
    return true;
  } catch (const std::exception& e) {
    log::error("assets", "ZIP index failed: {}", e.what());
    return false;
  }
}
bool PackageAssets::open_obb(const std::string& path) {
  try {
    std::shared_ptr<const Index> published;
    std::unique_lock lock(index_mutex);
    ZipRecords records;
    if (!read_zip(records, path, paths::utf8(host_path(path).filename()) + '/')) {
      log::error("assets", "OBB ZIP index rejected: {}", path);
      return false;
    }
    auto next = std::make_shared<Index>(*current_index);
    add_archive(*next, records);
    finish_inventory(*next);
    published = std::move(next);
    current_index.swap(published);
    return true;
  } catch (const std::exception& e) {
    log::error("assets", "OBB index failed: {}", e.what());
    return false;
  }
}
std::optional<AssetEntry> PackageAssets::find(std::string_view name) const {
  auto record = lookup(name);
  if (!record) return {};
  auto offset = record->payload.load(std::memory_order_relaxed);
  if (!offset) {
    ArchiveReader file(*record->catalog->file);
    if (!file.valid()) return {};
    offset = resolve_payload(*record, file);
    if (!offset) return {};
  }
  return AssetEntry{std::string(record->name()), record->size, record->method != 0,
                    record->method ? 0 : offset};
}
namespace {
std::vector<std::string> list_children(std::string_view dir, bool files_only) {
  while (dir.ends_with('/')) dir.remove_suffix(1);
  std::shared_ptr<const Index> index;
  {
    std::shared_lock lock(index_mutex);
    index = current_index;
  }
  auto it = index->directories.find(dir);
  if (it == index->directories.end()) return {};
  auto& group = it->second;
  // Only sort directories an app actually lists. Other readers hold the
  // same snapshot through a remount and wait for this directory alone.
  std::call_once(group.sorted, [&] { sort_directory(group.children); });
  std::vector<std::string> result;
  result.reserve(group.children.size());
  for (const auto& [name, file] : group.children)
    if (!files_only || file) result.emplace_back(name);
  return result;
}
}  // namespace
std::vector<std::string> PackageAssets::list(std::string_view dir) const {
  return list_children(dir, false);
}
std::vector<std::string> PackageAssets::list_files(std::string_view dir) const {
  return list_children(dir, true);
}
namespace {
template <class Stream>
std::unique_ptr<AssetStream> open_zip_stream(std::string_view name) {
  auto record = lookup(name);
  if (!record) return {};
  if (record->encrypted || (record->method != 0 && record->method != 8)) {
    log::error("assets", "Unsupported ZIP compression/encryption for {}", name);
    return {};
  }
  auto stream = std::make_unique<Stream>(*record);
  if (!stream->valid()) return {};
  return stream;
}
}  // namespace
std::unique_ptr<AssetStream> PackageAssets::open(std::string_view name) const {
  return open_zip_stream<SharedZipStream>(name);
}
std::unique_ptr<AssetStream> PackageAssets::open_caller_locked(std::string_view name) const {
  return open_zip_stream<ZipStream>(name);
}
}  // namespace venture::android
