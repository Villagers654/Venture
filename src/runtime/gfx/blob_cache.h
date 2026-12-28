#pragma once
// EGL_ANDROID_blob_cache for guest GLES on ANGLE. AOSP libEGL gives every app
// one persistent blob cache (frameworks/native/opengl/libs/EGL/egl_cache.cpp,
// BlobCache.cpp, FileBlobCache.cpp): the framework names the file
// (ActivityThread.setupGraphicsSupport -> HardwareRenderer.setupDiskCache ->
// egl_set_cache_filename) and libEGL installs set/get callbacks on the driver
// display at initialization. ANGLE keeps its linked programs, compiled
// shaders and Vulkan pipeline cache there.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>

namespace venture::gfx {
// Thread-safe key/value store with AOSP BlobCache semantics.
class BlobStore {
 public:
  struct Limits {
    std::size_t key, value, total;
  };
  explicit BlobStore(Limits limits);
  // Pairs over a limit are not cached. When the total limit would be
  // exceeded, random entries are evicted until at most half of it is used.
  void set(const void* key, std::size_t key_size, const void* value,
           std::size_t value_size);
  // Returns the value size (0 when absent); copies only if it fits.
  std::size_t get(const void* key, std::size_t key_size, void* value,
                  std::size_t value_size) const;
  std::size_t entries() const;
  std::size_t total_bytes() const;
  // Adds the file's entries absent from the store. A file whose header
  // (format, identity), sizes or checksum do not match contributes nothing.
  bool load(const std::filesystem::path& file, std::string_view identity);
  // Writes a temporary file and renames it over `file`.
  bool save(const std::filesystem::path& file, std::string_view identity) const;

 private:
  // The immutable allocation contains the exact on-disk record. Snapshots
  // pin the bytes without copying either the binary key or the value.
  struct Entry {
    std::shared_ptr<const char[]> bytes;
    std::uint32_t key_size, value_size;
    // Compare the first eight bytes inline while sorting a save snapshot.
    std::uint64_t prefix = 0;
    static constexpr std::size_t header = 2 * sizeof(std::uint32_t);
    Entry(std::string_view key, std::string_view value);
    std::string_view key() const { return {bytes.get() + header, key_size}; }
    const char* value() const { return bytes.get() + header + key_size; }
    std::size_t size() const { return std::size_t(key_size) + value_size; }
  };
  struct KeyHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view key) const { return std::hash<std::string_view>{}(key); }
    std::size_t operator()(const Entry& entry) const { return (*this)(entry.key()); }
  };
  struct SameKey {
    using is_transparent = void;
    bool operator()(const Entry& a, const Entry& b) const { return a.key() == b.key(); }
    bool operator()(const Entry& a, std::string_view b) const { return a.key() == b; }
    bool operator()(std::string_view a, const Entry& b) const { return a == b.key(); }
  };
  using Entries = std::unordered_set<Entry, KeyHash, SameKey>;
  void evict_locked();
  void set_locked(Entry entry, bool replace);
  Limits limits_;
  mutable std::mutex lock_;
  Entries entries_;
  std::size_t total_ = 0;
  std::uint64_t random_;
};

// HardwareRenderer.setupDiskCache: the app's persistent cache file.
void set_blob_cache_file(const std::filesystem::path& file);
// egl_cache_t::initialize: install the callbacks on the initialized display.
void install_blob_cache(void* display);
// Flush pending blobs on pause/restart as well as atexit. No-op until loaded.
void flush_blob_cache() noexcept;
}  // namespace venture::gfx
