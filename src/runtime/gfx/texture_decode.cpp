#include "gfx/texture_decode.h"
#include "platform/cpu_affinity.h"

#include <astcenc.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cfenv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <format>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <latch>
#include <unordered_map>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <thread>
#if defined(__SSE2__) || defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#elif defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "common/log.h"
#include "common/digest.h"
#include "common/file_ops.h"
#include "common/paths.h"
#include "common/process.h"

namespace venture::gfx {
namespace {
constexpr std::array<std::array<unsigned, 2>, 14> block_sizes{{{4, 4},
                                                               {5, 4},
                                                               {5, 5},
                                                               {6, 5},
                                                               {6, 6},
                                                               {8, 5},
                                                               {8, 6},
                                                               {8, 8},
                                                               {10, 5},
                                                               {10, 6},
                                                               {10, 8},
                                                               {10, 10},
                                                               {12, 10},
                                                               {12, 12}}};
void check_astc(astcenc_error e) {
  if (e != ASTCENC_SUCCESS)
    throw std::runtime_error(astcenc_get_error_string(e));
}
struct Decoder {
  astcenc_context* context = nullptr;
  std::mutex lock;
  Decoder(AstcFormat format, unsigned workers) {
    astcenc_config config{};
    check_astc(astcenc_config_init(
        format.srgb ? ASTCENC_PRF_LDR_SRGB : ASTCENC_PRF_LDR,
        format.block_width, format.block_height, 1, ASTCENC_PRE_FASTEST,
        ASTCENC_FLG_DECOMPRESS_ONLY, &config));
    check_astc(astcenc_context_alloc(&config, workers, &context));
  }
  ~Decoder() { astcenc_context_free(context); }
};
std::shared_ptr<Decoder> decoder(AstcFormat format, unsigned workers) {
  static std::mutex lock;
  static std::map<std::tuple<unsigned, unsigned, bool, unsigned>,
                  std::shared_ptr<Decoder>>
      contexts;
  std::lock_guard guard(lock);
  auto& result =
      contexts[{format.block_width, format.block_height, format.srgb, workers}];
  if (!result) result = std::make_shared<Decoder>(format, workers);
  return result;
}
}  // namespace
bool native_astc_setting(const char* value) noexcept {
  if (!value) return true;
  const std::string_view v(value);
  return v != "0" && v != "off" && v != "false" && v != "never";
}
bool native_astc_allowed() noexcept {
  static const bool allowed = native_astc_setting(std::getenv("VENTURE_NATIVE_ASTC"));
  return allowed;
}
bool astc_format(std::uint32_t format, AstcFormat& out) {
  bool srgb = format >= 0x93D0 && format <= 0x93DD;
  const auto index = format - (srgb ? 0x93D0 : 0x93B0);
  if (index >= block_sizes.size()) return false;
  out = {block_sizes[index][0], block_sizes[index][1], srgb};
  return true;
}
std::uint64_t astc_size(std::uint32_t f, std::uint32_t w, std::uint32_t h,
                        std::uint32_t layers) {
  AstcFormat format{};
  if (!astc_format(f, format)) return 0;
  const auto x =
      (std::uint64_t(w) + format.block_width - 1) / format.block_width;
  const auto y =
      (std::uint64_t(h) + format.block_height - 1) / format.block_height;
  if (x && y > UINT64_MAX / x / 16 / std::max(layers, 1u)) return 0;
  return x * y * layers * 16;
}
namespace {
void check_astc_image(std::uint32_t f, std::uint32_t w, std::uint32_t h,
                      std::uint32_t layers,
                      std::span<const std::uint8_t> blocks) {
  AstcFormat format{};
  // Bounds also prevent corrupt cache files or malformed guest dimensions from
  // producing unbounded allocations before GL's own limit validation.
  if (!astc_format(f, format) || !w || !h || !layers || w > 32768 ||
      h > 32768 || layers > 2048 ||
      std::uint64_t(w) * h * layers > (1ull << 28) ||
      blocks.size() != astc_size(f, w, h, layers))
    throw std::invalid_argument("Invalid packed ASTC LDR image");
}
// Decoded and transcoded textures of one cache directory live in one append-only
// pack file, written by a background thread. One file per mip cost a create,
// write, rename and close each, through every file system filter: The Walking
// Dead's level load spent 8 of its 10.5 s render-thread freeze there, against
// 0.7 s of decoding. Records are [key size, data size, data check, key check],
// the key, then the data. One process per directory writes (a file lock);
// others only read. Cache failures only cost time.
constexpr char kPackMagic[4] = {'V', 'T', 'X', '1'};
constexpr std::uint64_t kPackLimit = 4ull << 30;
constexpr std::uint64_t kPendingLimit = 512ull << 20;
constexpr std::size_t kKeyLimit = 4096;
struct PackHeader {
  std::uint32_t key_size, data_size, data_check, key_check;
};
static_assert(sizeof(PackHeader) == 16);
// Keep the existing on-disk check. Full 32-byte groups can be checked
// immediately after each read while still hot in the CPU cache.
struct PackCheck {
  explicit PackCheck(std::size_t size) { lane[0] ^= size; }
  void blocks(std::span<const std::uint8_t> bytes) {
    for (std::size_t i = 0; i < bytes.size(); i += 32)
      for (int k = 0; k < 4; ++k) {
        std::uint64_t w;
        std::memcpy(&w, bytes.data() + i + 8 * k, 8);
        lane[k] = (lane[k] ^ w) * 0xff51afd7ed558ccdull;
        lane[k] ^= lane[k] >> 32;
      }
  }
  std::uint32_t finish(std::span<const std::uint8_t> bytes) {
    const auto full = bytes.size() / 32 * 32;
    blocks(bytes.first(full));
    const auto tail = bytes.subspan(full);
    std::uint64_t h = lane[0] ^ (lane[1] * 0x100000001b3ull) ^
                      (lane[2] * 0xff51afd7ed558ccdull) ^ (lane[3] * 0xc4ceb9fe1a85ec53ull);
    for (auto byte : tail) h = (h ^ byte) * 0x100000001b3ull;
    h ^= h >> 29;
    return std::uint32_t(h);
  }
  std::uint64_t lane[4] = {0x9e3779b97f4a7c15ull, 0xc2b2ae3d27d4eb4full,
                           0x165667b19e3779f9ull, 0x27d4eb2f165667c5ull};
};
std::uint32_t pack_check(const std::uint8_t* p, std::size_t size) {
  return PackCheck(size).finish({p, size});
}
std::FILE* open_pack(const std::filesystem::path& file, const char* mode) {
#ifdef _WIN32
  const std::wstring wide(mode, mode + std::strlen(mode));
  return _wfopen(paths::io_path(file).c_str(), wide.c_str());
#else
  return std::fopen(paths::io_path(file).c_str(), mode);
#endif
}
bool seek(std::FILE* f, std::uint64_t offset) {
#ifdef _WIN32
  return _fseeki64(f, static_cast<long long>(offset), SEEK_SET) == 0;
#else
  return fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}
// Reads at an offset without stdio's buffer. glibc's fseek keeps a buffer that covers
// the target, so a buffered reader returned bytes rewritten in place after it filled
// (a damaged record then passed its check from the stale copy and was never replaced).
bool read_at(std::FILE* f, std::uint64_t offset, void* out, std::size_t size) {
  auto* p = static_cast<char*>(out);
  while (size) {
#ifdef _WIN32
    OVERLAPPED at{};
    at.Offset = static_cast<DWORD>(offset);
    at.OffsetHigh = static_cast<DWORD>(offset >> 32);
    DWORD n = 0;
    const auto chunk = static_cast<DWORD>(std::min<std::size_t>(size, 1u << 30));
    if (!ReadFile(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f))), p, chunk, &n, &at) || !n) return false;
#else
    const auto n = ::pread(fileno(f), p, size, static_cast<off_t>(offset));
    if (n <= 0) return false;
#endif
    p += n;
    offset += static_cast<std::uint64_t>(n);
    size -= static_cast<std::size_t>(n);
  }
  return true;
}
using Pixels = std::vector<std::uint8_t>;
class TexturePack {
 public:
  explicit TexturePack(const std::filesystem::path& directory) : file_(directory / "textures.vtx") {
    std::error_code error;
    std::filesystem::create_directories(paths::io_path(directory), error);
    if (error) return;
    try {
      lock_ = std::make_unique<FileLock>(directory / "textures.lock", false);
    } catch (...) {
      // Another process owns this directory's pack: read only.
    }
    std::uint64_t good = 0;
    auto size = std::filesystem::file_size(paths::io_path(file_), error);
    if (error) size = 0;
    reader_ = size >= 4 ? open_pack(file_, "rb") : nullptr;
    if (reader_) {
      char magic[4]{};
      if (std::fread(magic, 1, 4, reader_) == 4 && !std::memcmp(magic, kPackMagic, 4)) {
        good = 4;
        std::string key;
        PackHeader h{};
        while (good + sizeof(h) <= size && seek(reader_, good) && std::fread(&h, sizeof(h), 1, reader_) == 1) {
          const auto next = good + sizeof(h) + h.key_size + h.data_size;
          if (h.key_size > kKeyLimit || next > size) break;  // a torn tail
          key.resize(h.key_size);
          if (std::fread(key.data(), 1, key.size(), reader_) != key.size() ||
              pack_check(reinterpret_cast<const std::uint8_t*>(key.data()), key.size()) != h.key_check)
            break;
          index_.insert_or_assign(key, good);
          good = next;
        }
      }
    }
    if (lock_) {
      if (reader_ && good != size) {
        // A torn tail from a killed process, or another format: cut it before appending.
        std::fclose(reader_);
        reader_ = nullptr;
        if (good) std::filesystem::resize_file(paths::io_path(file_), good, error);
        if (error) good = 0;
      }
      if (!good) {
        index_.clear();
        if (std::FILE* f = open_pack(file_, "wb")) {
          good = std::fwrite(kPackMagic, 1, 4, f) == 4 ? 4 : 0;
          std::fclose(f);
        }
      }
      writer_ = good ? open_pack(file_, "ab") : nullptr;
      if (!reader_ && good) reader_ = open_pack(file_, "rb");
    }
    end_ = good;
    if (writer_) std::thread([this, directory] { run(directory); }).detach();
  }
  struct Lookup {
    // Keep the offset on a miss so a second job can replace a damaged
    // record but cannot append another copy after the first one finished.
    std::uint64_t offset = 0;
    AstcUpload ready;
  };
  bool find(const std::string& key, std::size_t size, Pixels& out, Lookup& result) {
    {
      std::lock_guard held(mutex_);
      if (const auto it = pending_.find(key); it != pending_.end()) {
        if (it->second->size() != size) return false;
        result.ready = it->second;
        return true;
      }
      const auto it = index_.find(key);
      if (it == index_.end() || !reader_) return false;
      result.offset = it->second;
      for (const auto& entry : recent_) {
        if (entry.offset != result.offset) continue;
        if (auto pixels = entry.upload.lock(); pixels && pixels->size() == size) {
          result.ready = std::move(pixels);
          return true;
        }
      }
    }
    // Records are append-only and reader_ stays open. Positional reads
    // don't share a cursor and can proceed independently of the writer.
    // Verify the on-disk key as well as the data. A small mip fits in
    // the same read as its key.
    std::array<std::uint8_t, sizeof(PackHeader) + kKeyLimit> record;
    if (key.size() > kKeyLimit) return false;
    const auto prefix = sizeof(PackHeader) + key.size();
    const bool small = size <= record.size() - prefix;
    if (!read_at(reader_, result.offset, record.data(), prefix + (small ? size : 0))) return false;
    PackHeader h;
    std::memcpy(&h, record.data(), sizeof(h));
    const auto* stored = record.data() + sizeof(h);
    if (h.key_size != key.size() || h.data_size != size || std::memcmp(stored, key.data(), key.size()) ||
        h.key_check != pack_check(stored, key.size())) return false;
    if (small) {
      out.assign(stored + key.size(), stored + key.size() + size);
      return pack_check(out.data(), size) == h.data_check;
    }
    // Grow and check in cache-sized reads. Each complete chunk contains
    // whole 32-byte groups, so only the last read can have a tail.
    constexpr std::size_t chunk = 256 * 1024;
    PackCheck check(size);
    std::size_t pos = 0;
    const auto offset = result.offset + prefix;
    out.reserve(size);
    while (size - pos > chunk) {
      if (out.size() < pos + chunk) out.resize(pos + chunk);
      if (!read_at(reader_, offset + pos, out.data() + pos, chunk)) return false;
      check.blocks({out.data() + pos, chunk});
      pos += chunk;
    }
    out.resize(size);
    if (!read_at(reader_, offset + pos, out.data() + pos, size - pos)) return false;
    return check.finish({out.data() + pos, size - pos}) == h.data_check;
  }
  void remember(std::uint64_t offset, const AstcUpload& pixels) {
    std::lock_guard held(mutex_);
    remember_locked(offset, pixels);
  }
  void store(const std::string& key, const Lookup& prior, const Pixels& data, AstcUpload owner = {}) {
    if (key.size() > kKeyLimit || data.size() > UINT32_MAX) return;
    try {
      std::lock_guard held(mutex_);
      const auto bytes = sizeof(PackHeader) + key.size() + data.size();
      if (!writer_ || end_ + pending_bytes_ + bytes > kPackLimit || pending_bytes_ + bytes > kPendingLimit ||
          pending_.contains(key)) return;
      if (const auto it = index_.find(key); it != index_.end() && it->second != prior.offset) return;
      // Allocate a private pixel buffer before its small control block.
      // This lets a run of same-sized copies reuse the writer's freed storage.
      if (!owner) owner = std::make_shared<const Pixels>(Pixels(data));
      pending_.emplace(key, std::move(owner));
      pending_bytes_ += bytes;
      changed_.notify_one();
    } catch (...) {}
  }
  void flush() {
    std::unique_lock held(mutex_);
    changed_.notify_one();
    flushed_.wait(held, [&] { return pending_.empty() || !writer_; });
  }

 private:
  void run(std::filesystem::path directory) {
    // One-file-per-mip entries of earlier builds.
    std::error_code error;
    for (std::filesystem::directory_iterator it(paths::io_path(directory), error), last; !error && it != last; it.increment(error)) {
      const auto extension = it->path().extension();
      if (extension == ".rgba" || extension == ".bc7" || extension == ".tmp") {
        std::error_code ignored;
        std::filesystem::remove(it->path(), ignored);
      }
    }
    std::unique_lock held(mutex_);
    for (;;) {
      changed_.wait(held, [&] { return !pending_.empty(); });
      while (!pending_.empty()) {
        // The writer alone erases entries. Map insertions keep this node
        // stable and lookups can share the pixels right up to publication.
        auto it = pending_.begin();
        const auto& key = it->first;
        const auto& data = *it->second;
        held.unlock();
        const PackHeader h{std::uint32_t(key.size()), std::uint32_t(data.size()), pack_check(data.data(), data.size()),
                           pack_check(reinterpret_cast<const std::uint8_t*>(key.data()), key.size())};
        const bool ok = std::fwrite(&h, sizeof(h), 1, writer_) == 1 && std::fwrite(key.data(), 1, key.size(), writer_) == key.size() &&
                        std::fwrite(data.data(), 1, data.size(), writer_) == data.size() && std::fflush(writer_) == 0;
        held.lock();
        pending_bytes_ -= sizeof(h) + key.size() + data.size();
        if (!ok) {
          // A short write leaves a torn record, which the next open truncates.
          std::fclose(writer_);
          writer_ = nullptr;
          pending_.clear();
          pending_bytes_ = 0;
          flushed_.notify_all();
          return;
        }
        index_.insert_or_assign(key, end_);
        remember_locked(end_, it->second);
        end_ += sizeof(h) + key.size() + data.size();
        pending_.erase(it);
      }
      flushed_.notify_all();
    }
  }
  std::filesystem::path file_;
  std::unique_ptr<FileLock> lock_;
  std::mutex mutex_;
  std::condition_variable changed_, flushed_;
  std::FILE* reader_ = nullptr;
  std::FILE* writer_ = nullptr;
  std::unordered_map<std::string, std::uint64_t> index_;
  std::map<std::string, AstcUpload> pending_;
  // Adjacent jobs can alternate between images or mip levels. Keep a
  // bounded set of weak references, independent of pack size. Offsets
  // identify immutable records, including replacements after a short read.
  struct Recent {
    std::uint64_t offset = 0;
    std::weak_ptr<const Pixels> upload;
  };
  std::array<Recent, 8> recent_;
  std::size_t next_ = 0;
  void remember_locked(std::uint64_t offset, const AstcUpload& pixels) {
    recent_[next_] = {offset, pixels};
    next_ = (next_ + 1) % recent_.size();
  }
  std::uint64_t pending_bytes_ = 0, end_ = 0;
};
std::mutex packs_lock;
std::map<std::filesystem::path, std::unique_ptr<TexturePack>>& packs() {
  // Never destroyed: writer threads outlive static destruction.
  static auto* value = new std::map<std::filesystem::path, std::unique_ptr<TexturePack>>;
  return *value;
}
TexturePack* pack(const std::filesystem::path& directory) {
  std::lock_guard held(packs_lock);
  auto& p = packs()[directory];
  if (!p) p = std::make_unique<TexturePack>(directory);
  return p.get();
}
// Uploads share their immutable results with the writer. Callers of the
// mutable vector API need independent storage.
template <bool share, class Produce>
auto cached(const std::filesystem::path& cache_directory, const std::string& key,
            std::size_t size, std::size_t input_size, Pixels output, Produce produce) {
  const bool trace = log::level() <= log::Level::debug;
  const auto begin = trace ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  // A worker may have a same-sized input from its preceding job. A
  // partial pack read still falls back to replacing the entire output.
  if (output.capacity() != size) Pixels().swap(output);
  TexturePack::Lookup result;
  auto* store = cache_directory.empty() ? nullptr : pack(cache_directory);
  const bool hit = store && store->find(key, size, output, result);
  if (!hit) {
    // A short pack read can leave a prefix of the output allocated.
    output.resize(size);
    produce(output);
  }
  if (trace) log::debug("gfx", "Texture cache {}: input={} output={} elapsed_us={}",
      hit ? "hit" : "miss", input_size, size, std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - begin).count());
  if constexpr (share) {
    if (result.ready) return result.ready;
    auto shared = std::make_shared<const Pixels>(std::move(output));
    if (hit) store->remember(result.offset, shared);
    else if (store) store->store(key, result, *shared, shared);
    return shared;
  } else {
    if (result.ready) output.assign(result.ready->begin(), result.ready->end());
    else if (store && !hit) store->store(key, result, output);
    return output;
  }
}
// Decoder and encoder workers: a fixed pool instead of new threads for every
// mip (thread creation alone took 0.5-1 s of a level load). The caller runs
// index 0; a queued index that starts late finds no work left.
void parallel(unsigned workers, const std::function<void(unsigned)>& job) {
  struct Pool {
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<std::function<void()>> queue;
    explicit Pool(unsigned threads) {
      for (unsigned i = 0; i < threads; ++i)
        std::thread([this] {
          for (;;) {
            std::unique_lock held(mutex);
            ready.wait(held, [&] { return !queue.empty(); });
            auto task = std::move(queue.front());
            queue.pop_front();
            held.unlock();
            task();
          }
        }).detach();
    }
  };
  if (workers <= 1) {
    job(0);
    return;
  }
  // Never destroyed: its threads outlive static destruction.
  static auto* pool = new Pool(std::clamp(platform::usable_cpu_count() / 2, 2u, 8u) - 1);
  std::latch done(workers - 1);
  {
    std::lock_guard held(pool->mutex);
    for (unsigned t = 1; t < workers; ++t) pool->queue.emplace_back([&job, &done, t] { job(t); done.count_down(); });
  }
  pool->ready.notify_all();
  job(0);
  done.wait();
}
}  // namespace
void flush_texture_caches() {
  std::vector<TexturePack*> all;
  {
    std::lock_guard held(packs_lock);
    for (auto& [directory, p] : packs()) all.push_back(p.get());
  }
  for (auto* p : all) p->flush();
}
namespace {
// The canonical 2D LDR void extent has all four extents set to ones.
// U8 output uses the high byte of each little-endian UNORM16 channel
// for both LDR profiles. Leave every other header to astcenc.
bool solid_header(const std::uint8_t* src) {
  constexpr std::uint8_t header[]{0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  return !std::memcmp(src, header, sizeof(header));
}

bool solid_astc(std::span<const std::uint8_t> blocks) {
  for (std::size_t i = 0; i < blocks.size(); i += 16)
    if (!solid_header(blocks.data() + i)) return false;
  return true;
}

void write_tile(const std::uint8_t* src, std::uint8_t* dst, unsigned width) {
  const std::array pixel{src[9], src[11], src[13], src[15]};
  const std::array row{pixel, pixel, pixel, pixel};
  for (unsigned y = 0; y < 4; ++y)
    std::memcpy(dst + width * y * 4, row.data(), 16);
}

void decode_solid_astc(AstcFormat format, unsigned w, unsigned h, unsigned layers,
                       const std::uint8_t* src, std::uint8_t* dst) {
  if (format.block_width == 4 && format.block_height == 4 && w % 4 == 0 && h % 4 == 0) {
    for (unsigned row = 0; row < h / 4 * layers; ++row)
      for (unsigned x = 0; x < w; x += 4, src += 16)
        write_tile(src, dst + row * w * 16 + x * 4, w);
    return;
  }
  for (unsigned layer = 0; layer < layers; ++layer) {
    for (unsigned y = 0; y < h; y += format.block_height) {
      const unsigned rows = std::min(format.block_height, h - y);
      for (unsigned x = 0; x < w; x += format.block_width, src += 16) {
        const unsigned count = std::min(format.block_width, w - x);
        const std::array pixel{src[9], src[11], src[13], src[15]};
        std::array<std::uint8_t, 12 * 4> row;
        for (unsigned i = 0; i < count; ++i)
          std::memcpy(row.data() + i * 4, pixel.data(), 4);
        for (unsigned i = 0; i < rows; ++i)
          std::memcpy(dst + ((y + i) * w + x) * 4, row.data(), count * 4);
      }
    }
    dst += std::size_t(w) * h * 4;
  }
}

void decode_into(std::uint32_t f, std::uint32_t w, std::uint32_t h,
                 std::uint32_t layers, std::span<const std::uint8_t> blocks,
                 std::span<std::uint8_t> output) {
  AstcFormat format{};
  astc_format(f, format);
  if (solid_astc(blocks))
    return decode_solid_astc(format, w, h, layers, blocks.data(), output.data());
  // astcenc hands out 128 blocks at a time. A smaller image has
  // nothing for a second thread to decode, regardless of footprint.
  const unsigned workers =
      blocks.size() / layers <= 128 * 16
          ? 1
          : std::clamp(platform::usable_cpu_count() / 2, 1u, 8u);
  auto context = decoder(format, workers);
  std::lock_guard decode_lock(context->lock);
  const astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B,
                                ASTCENC_SWZ_A};
  const auto stride = blocks.size() / layers;
  for (unsigned layer = 0; layer < layers; ++layer) {
    void* slice = output.data() + static_cast<std::size_t>(layer) * w * h * 4;
    astcenc_image image{w, h, 1, ASTCENC_TYPE_U8, &slice};
    std::array<astcenc_error, 8> results;
    parallel(workers, [&](unsigned index) {
      results[index] = astcenc_decompress_image(
          context->context, blocks.data() + layer * stride, stride, &image,
          &swizzle, index);
    });
    // Reset even after a corrupt block: cached contexts must remain reusable.
    auto reset = astcenc_decompress_reset(context->context);
    for (unsigned t = 0; t < workers; ++t) check_astc(results[t]);
    check_astc(reset);
  }
}
// BC7 mode 6 (one subset, RGBA 7-bit endpoints with a p-bit each, 4-bit
// indices) as in the Vulkan HLE's shaders/bc7_encode.comp: principal-axis
// endpoints, nearest indices, one least-squares refit. Alpha weighs more than
// a color channel, and texels that are fully transparent (0) or opaque (255)
// decode exactly, since mode 6 shares each index between color and alpha.
namespace bc7 {
// nearbyint in the current rounding mode, without the library call (v in [-1, 128]).
inline int round_even(float v) {
#if defined(__SSE2__) || defined(_M_X64) || defined(__x86_64__)
  return _mm_cvtss_si32(_mm_set_ss(v));
#else
  return int(std::nearbyint(v));
#endif
}
constexpr unsigned weights[16] = {0,  4,  9,  13, 17, 21, 26, 30,
                                  34, 38, 43, 47, 51, 55, 60, 64};
constexpr float weight[4] = {1, 1, 1, 16}, root_weight[4] = {1, 1, 1, 4};
using Vec = std::array<float, 4>;
using Endpoint = std::array<unsigned, 4>;
float weighted(const Vec& a, const Vec& b) {
  float sum = 0;
  for (int c = 0; c < 4; ++c) sum += a[c] * weight[c] * b[c];
  return sum;
}
struct Block {
  Vec texels[16];
  unsigned indices[16]{};
  Endpoint low{}, high{};  // 7-bit endpoints
  unsigned low_p = 0, high_p = 0;
  float min_alpha = 0, max_alpha = 0;
  // Nearest endpoint; alpha 0 needs p-bit 0 and alpha 255 p-bit 1.
  static void quantize(Vec v, int exact_alpha, Endpoint& q, unsigned& pbit) {
    for (auto& c : v) c = std::clamp(c, 0.0f, 255.0f);
    if (exact_alpha >= 0) {
      // The alpha fixes the shared p-bit. No other candidate can win.
      pbit = unsigned(exact_alpha) & 1;
      for (int i = 0; i < 3; ++i)
        q[i] = unsigned(std::clamp(round_even((v[i] - float(pbit)) * 0.5f), 0, 127));
      q[3] = unsigned(exact_alpha) >> 1;
      return;
    }
    float best = 1e30f;
    for (unsigned b = 0; b < 2; ++b) {
      Endpoint c;
      Vec d;
      for (int i = 0; i < 4; ++i) {
        c[i] = unsigned(std::clamp(round_even((v[i] - float(b)) * 0.5f), 0, 127));
        d[i] = float(c[i] * 2 + b) - v[i];
      }
      if (float e = weighted(d, d); e < best) {
        best = e;
        q = c;
        pbit = b;
      }
    }
  }
  // The lower-alpha end takes the block's alpha 0, the higher its alpha 255.
  void set_endpoints(Vec a, Vec b) {
    if (a[3] > b[3]) std::swap(a, b);
    int exact_a = min_alpha == 0 ? 0 : max_alpha == 255 && a[3] >= 254.5f ? 255 : -1;
    int exact_b = max_alpha == 255 ? 255 : min_alpha == 0 && b[3] <= 0.5f ? 0 : -1;
    quantize(a, exact_a, low, low_p);
    quantize(b, exact_b, high, high_p);
  }
  // When both exact alpha values occur and there are no others, the
  // selectors are fixed at 0 and 15. The least-squares cross term is zero
  // and each endpoint is its group's mean, independent of the first fit.
  bool fit_cutout() {
    if (min_alpha != 0 || max_alpha != 255) return false;
    Vec sums[2]{};
    unsigned counts[2]{};
    for (unsigned i = 0; i < 16; ++i) {
      const auto alpha = texels[i][3];
      if (alpha != 0 && alpha != 255) return false;
      const unsigned group = alpha == 255;
      indices[i] = group * 15;
      ++counts[group];
      for (int c = 0; c < 4; ++c) sums[group][c] += texels[i][c];
    }
    for (unsigned group = 0; group < 2; ++group)
      for (auto& component : sums[group]) component /= counts[group];
    set_endpoints(sums[0], sums[1]);
    return true;
  }
  // Nearest index per texel: the projection's rounding and its neighbours,
  // since the weights are close to, but not exactly, k * 64 / 15.
  void choose_indices() {
    unsigned e0[4], e1[4];
    Vec base, axis;
    for (int c = 0; c < 4; ++c) {
      e0[c] = low[c] * 2 + low_p;
      e1[c] = high[c] * 2 + high_p;
      base[c] = float(e0[c]);
      axis[c] = float(e1[c]) - base[c];
    }
    const float length2 = weighted(axis, axis);
    if (length2 == 0) {
      std::fill_n(indices, 16, 0);
      return;
    }
    Vec palette[16];
    for (unsigned k = 0; k < 16; ++k)
      for (int c = 0; c < 4; ++c)
        palette[k][c] = float((e0[c] * (64 - weights[k]) + e1[c] * weights[k] + 32) >> 6);
    // Keep the independent projections together so the compiler can
    // vectorize them even when a texel needs a special alpha search.
    int guesses[16];
    for (unsigned i = 0; i < 16; ++i) {
      Vec offset;
      for (int c = 0; c < 4; ++c) offset[c] = texels[i][c] - base[c];
      const float t = weighted(offset, axis) / length2;
      guesses[i] = std::clamp(int(t * 15 + 0.5f), 0, 15);
    }
    const auto error = [&](unsigned i, unsigned k) {
      Vec d;
      for (int c = 0; c < 4; ++c) d[c] = palette[k][c] - texels[i][c];
      return weighted(d, d);
    };
    const auto nearest = [&](unsigned i) {
      const int guess = guesses[i];
      const int left = std::max(guess - 1, 0), right = std::min(guess + 1, 15);
      const float a = error(i, left), b = error(i, guess), c = error(i, right);
      return a <= b && a <= c ? left : b <= c ? guess : right;
    };
    if ((min_alpha != 0 && max_alpha != 255) || e0[3] == e1[3]) {
      for (unsigned i = 0; i < 16; ++i) indices[i] = nearest(i);
      return;
    }
    // set_endpoints fixes every exact alpha present to one endpoint.
    // A selector at weight w from that endpoint still rounds to alpha
    // zero when span*w < 32, or to 255 when span*w <= 32. With a
    // minimum nonzero weight of 4, spans above 8 force one index.
    const unsigned span = e1[3] - e0[3];
    unsigned reach = 0;
    if (span <= 8) {
      const unsigned limit = e1[3] == 255 ? 32 : 31;
      while (span * weights[reach + 1] <= limit) ++reach;
    }
    for (unsigned i = 0; i < 16; ++i) {
      const auto alpha = texels[i][3];
      if (alpha != 0 && alpha != 255) {
        indices[i] = nearest(i);
        continue;
      }
      // Search in ascending order to retain the first minimum on ties.
      const unsigned first = alpha == 0 ? 0 : 15 - reach;
      indices[i] = first;
      if (!reach) continue;
      float best = error(i, first);
      for (unsigned k = first + 1; k <= first + reach; ++k) {
        if (const auto e = error(i, k); e < best) {
          indices[i] = k;
          best = e;
        }
      }
    }
  }
};
void store_words(std::uint64_t endpoints, std::uint64_t indices, std::uint8_t* out) {
  if constexpr (std::endian::native == std::endian::big) {
    endpoints = std::byteswap(endpoints);
    indices = std::byteswap(indices);
  }
  std::memcpy(out, &endpoints, 8);
  std::memcpy(out + 8, &indices, 8);
}

// The first selector has three bits. Flip both endpoint order and
// selectors when it would otherwise need a fourth bit. Leave bit 0
// free for the second endpoint's p-bit.
void store_indexed(const Block& b, bool swapped, std::uint64_t indices, std::uint8_t* out) {
  const auto& q0 = swapped ? b.high : b.low;
  const auto& q1 = swapped ? b.low : b.high;
  // In mode 6 the low word ends with p0. The high word contains p1,
  // the three-bit anchor and fifteen four-bit indices.
  std::uint64_t endpoints = 64;
  for (unsigned c = 0; c < 4; ++c) {
    endpoints |= std::uint64_t(q0[c]) << (7 + c * 14);
    endpoints |= std::uint64_t(q1[c]) << (14 + c * 14);
  }
  endpoints |= std::uint64_t(swapped ? b.high_p : b.low_p) << 63;
  if (swapped) indices ^= ~std::uint64_t{1};
  indices |= swapped ? b.low_p : b.high_p;
  store_words(endpoints, indices, out);
}
void store_block(const Block& b, std::uint8_t* out) {
  std::uint64_t indices = (b.indices[0] & 7u) << 1;
  for (unsigned i = 1; i < 16; ++i) indices |= std::uint64_t(b.indices[i]) << (i * 4);
  store_indexed(b, b.indices[0] >= 8, indices, out);
}
// A constant block has identical endpoints and zero indices. Alpha
// fixes their shared p-bit. Precompute the pair of seven-bit codes
// for each byte, rounding (value - p) / 2 to even at a half step.
constexpr auto uniform_pairs = [] {
  std::array<std::array<std::uint16_t, 256>, 2> pairs{};
  for (int p = 0; p < 2; ++p) {
    for (int value = 0; value < 256; ++value) {
      const int d = std::max(value - p, 0);
      const int q = std::min(d / 2 + (d % 4 == 3), 127);
      pairs[p][value] = std::uint16_t(q | (q << 7));
    }
  }
  return pairs;
}();

bool nearest_rounding() {
#if defined(__SSE2__) || defined(_M_X64) || defined(__x86_64__)
  return _MM_GET_ROUNDING_MODE() == _MM_ROUND_NEAREST;
#else
  return std::fegetround() == FE_TONEAREST;
#endif
}

void store_uniform(std::uint8_t r, std::uint8_t g, std::uint8_t b,
                   std::uint8_t a, std::uint8_t* out) {
  const std::uint64_t p = a & 1;
  const auto& pair = uniform_pairs[p];
  const std::uint64_t endpoints = 64 | (std::uint64_t(pair[r]) << 7) |
      (std::uint64_t(pair[g]) << 21) | (std::uint64_t(pair[b]) << 35) |
      (std::uint64_t(pair[a]) << 49) | (p << 63);
  store_words(endpoints, p, out);
}
// Check complete blocks in their original byte layout. Flat areas need no
// sixteen-pixel float conversion or per-channel bounds. Keep partial blocks
// on the edge-replication path.
bool encode_uniform(const std::uint8_t* src, std::size_t stride, std::uint8_t* out, bool nearest) {
  std::uint32_t pixel;
  std::memcpy(&pixel, src, sizeof(pixel));
  const std::uint64_t pair = pixel | (std::uint64_t(pixel) << 32);
  for (unsigned y = 0; y < 4; ++y) {
    std::uint64_t left, right;
    std::memcpy(&left, src + y * stride, sizeof(left));
    std::memcpy(&right, src + y * stride + sizeof(left), sizeof(right));
    if (left != pair || right != pair) return false;
  }
  if (nearest) {
    store_uniform(src[0], src[1], src[2], src[3], out);
    return true;
  }
  Block block;
  const Vec color{float(src[0]), float(src[1]), float(src[2]), float(src[3])};
  // With integer input, matching alpha's low bit costs at most one
  // unit of error per RGB channel. The other p-bit loses 16 on alpha
  // alone, so there is only one candidate even for intermediate alpha.
  Block::quantize(color, src[3], block.low, block.low_p);
  block.high = block.low;
  block.high_p = block.low_p;
  store_block(block, out);
  return true;
}
// Exact alpha forces the two selectors to 0 and 15. Reduce the
// two RGB sums in 16-bit lanes (at most 16 * 255) before converting
// to float. The opaque alpha sum gives the size of each group.
bool encode_cutout(const std::uint8_t* src, std::size_t stride, std::uint8_t* out) {
  Block block;
  Vec lo, hi;
  std::uint64_t selectors;
#if defined(__SSE2__) || defined(_M_X64) || defined(__x86_64__)
  const __m128i zero = _mm_setzero_si128();
  __m128i rows[4];
  for (unsigned y = 0; y < 4; ++y)
    rows[y] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + y * stride));
  const auto alpha_pair = [](__m128i x, __m128i y) {
    return _mm_packs_epi32(_mm_srli_epi32(x, 24), _mm_srli_epi32(y, 24));
  };
  const auto alpha = _mm_packus_epi16(alpha_pair(rows[0], rows[1]), alpha_pair(rows[2], rows[3]));
  const int mask = _mm_movemask_epi8(alpha);
  if (!mask || mask == 0xffff) return false;
  // Binary alpha equals its own sign extension.
  if (_mm_movemask_epi8(_mm_cmpeq_epi8(alpha, _mm_cmpgt_epi8(zero, alpha))) != 0xffff) return false;

  const auto pairs = _mm_and_si128(_mm_srli_epi16(alpha, 4), _mm_set1_epi16(255));
  selectors = std::uint64_t(_mm_cvtsi128_si64(_mm_packus_epi16(pairs, zero)));

  const auto sum = [&](const __m128i v) {
    return _mm_add_epi16(_mm_unpacklo_epi8(v, zero), _mm_unpackhi_epi8(v, zero));
  };
  __m128i low = zero, high = zero;
  for (unsigned y = 0; y < 4; ++y) {
    const auto group = _mm_srai_epi32(rows[y], 31);
    low = _mm_add_epi16(low, sum(_mm_andnot_si128(group, rows[y])));
    high = _mm_add_epi16(high, sum(_mm_and_si128(group, rows[y])));
  }
  const auto reduce = [&](const __m128i pair) {
    return _mm_unpacklo_epi16(_mm_add_epi16(pair, _mm_srli_si128(pair, 8)), zero);
  };
  const auto opaque = reduce(high);
  const unsigned n = _mm_cvtsi128_si32(_mm_srli_si128(opaque, 12)) / 255;
  _mm_storeu_ps(lo.data(), _mm_div_ps(_mm_cvtepi32_ps(reduce(low)), _mm_set1_ps(float(16 - n))));
  _mm_storeu_ps(hi.data(), _mm_div_ps(_mm_cvtepi32_ps(opaque), _mm_set1_ps(float(n))));
#elif defined(__AARCH64EL__) && defined(__ARM_NEON)
  uint8x16_t rows[4];
  for (unsigned y = 0; y < 4; ++y) rows[y] = vld1q_u8(src + y * stride);
  const auto alpha = vuzp2q_u8(vuzp2q_u8(rows[0], rows[1]), vuzp2q_u8(rows[2], rows[3]));
  // Incrementing in byte lanes maps 255 to zero and 0 to one.
  if (vmaxvq_u8(vaddq_u8(alpha, vdupq_n_u8(1))) > 1) return false;
  const auto packed = vshrn_n_u16(vreinterpretq_u16_u8(alpha), 4);
  selectors = vget_lane_u64(vreinterpret_u64_u8(packed), 0);
  if (!selectors || selectors == ~std::uint64_t{}) return false;

  uint16x8_t low = vdupq_n_u16(0), high = vdupq_n_u16(0);
  const auto sum = [](uint8x16_t v) { return vaddl_u8(vget_low_u8(v), vget_high_u8(v)); };
  for (unsigned y = 0; y < 4; ++y) {
    const auto group = vreinterpretq_u8_s32(vshrq_n_s32(vreinterpretq_s32_u8(rows[y]), 31));
    low = vaddq_u16(low, sum(vbicq_u8(rows[y], group)));
    high = vaddq_u16(high, sum(vandq_u8(rows[y], group)));
  }
  const auto reduce = [](uint16x8_t pair) { return vaddl_u16(vget_low_u16(pair), vget_high_u16(pair)); };
  const auto opaque = reduce(high);
  const unsigned n = vgetq_lane_u32(opaque, 3) / 255;
  vst1q_f32(lo.data(), vdivq_f32(vcvtq_f32_u32(reduce(low)), vdupq_n_f32(float(16 - n))));
  vst1q_f32(hi.data(), vdivq_f32(vcvtq_f32_u32(opaque), vdupq_n_f32(float(n))));
#else
  return false;
#endif
  Block::quantize(lo, 0, block.low, block.low_p);
  Block::quantize(hi, 255, block.high, block.high_p);
  // Each binary alpha byte gives a four-bit selector. The first
  // one is all zeros or all ones, so its high bit also gives the swap.
  store_indexed(block, selectors & 1, selectors & ~std::uint64_t{1}, out);
  return true;
}
void encode_block(const std::uint8_t* rgba, unsigned width, unsigned height,
                  unsigned bx, unsigned by, std::uint8_t* out, bool nearest) {
  const bool full = (bx + 1) * 4 <= width && (by + 1) * 4 <= height;
  if (full) {
    const auto* src = rgba + (std::size_t(by) * width + bx) * 16;
    const auto stride = std::size_t(width) * 4;
    if (encode_uniform(src, stride, out, nearest) || encode_cutout(src, stride, out)) return;
  }
  Block b;
  // Texels past the edge repeat the edge, so partial blocks fit only real
  // colors. The principal axis is fitted in the weighted space.
  Vec mean{}, lo{1e30f, 1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f, -1e30f};
  for (unsigned row = 0; row < 4; ++row) {
    const unsigned y = std::min(by * 4 + row, height - 1);
    const auto* line = rgba + std::size_t(y) * width * 4;
    for (unsigned col = 0; col < 4; ++col) {
      const auto* p = line + std::size_t(std::min(bx * 4 + col, width - 1)) * 4;
      for (int c = 0; c < 4; ++c) {
        b.texels[row * 4 + col][c] = p[c];
        const float w = p[c] * root_weight[c];
        mean[c] += w;
        lo[c] = std::min(lo[c], w);
        hi[c] = std::max(hi[c], w);
      }
    }
  }
  for (auto& c : mean) c *= 1.0f / 16;
  b.min_alpha = lo[3] / root_weight[3];
  b.max_alpha = hi[3] / root_weight[3];
  // A constant block has a zero axis, equal endpoints and only index 0.
  // Keep the same endpoint rounding and p-bits as the general fit.
  if (lo == hi) {
    b.set_endpoints(b.texels[0], b.texels[0]);
    store_block(b, out);
    return;
  }
  if (b.fit_cutout()) {
    store_block(b, out);
    return;
  }
  float covariance[4][4]{};
  for (unsigned i = 0; i < 16; ++i) {
    Vec d;
    for (int c = 0; c < 4; ++c) d[c] = b.texels[i][c] * root_weight[c] - mean[c];
    for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c) covariance[r][c] += d[r] * d[c];
  }
  // Principal axis by power iteration, from the bounding-box diagonal.
  Vec axis;
  for (int c = 0; c < 4; ++c) axis[c] = hi[c] - lo[c];
  for (int i = 0; i < 6; ++i) {
    Vec next{};
    float scale = 0;
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) next[r] += covariance[r][c] * axis[c];
      scale = std::max(scale, std::abs(next[r]));
    }
    if (scale == 0) break;
    for (int c = 0; c < 4; ++c) axis[c] = next[c] / scale;
  }
  float tmin = 0, tmax = 0;
  const float length2 = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2] + axis[3] * axis[3];
  if (length2 > 0) {
    for (auto& c : axis) c /= std::sqrt(length2);
    tmin = 1e30f;
    tmax = -1e30f;
    for (unsigned i = 0; i < 16; ++i) {
      float t = 0;
      for (int c = 0; c < 4; ++c) t += (b.texels[i][c] * root_weight[c] - mean[c]) * axis[c];
      tmin = std::min(tmin, t);
      tmax = std::max(tmax, t);
    }
  }
  Vec e0, e1;
  for (int c = 0; c < 4; ++c) {
    e0[c] = (mean[c] + axis[c] * tmin) / root_weight[c];
    e1[c] = (mean[c] + axis[c] * tmax) / root_weight[c];
  }
  b.set_endpoints(e0, e1);
  b.choose_indices();
  // Least-squares endpoints for those indices.
  float aa = 0, ab = 0, bb = 0;
  Vec ac{}, bc{};
  for (unsigned i = 0; i < 16; ++i) {
    const float wb = float(weights[b.indices[i]]) / 64, wa = 1 - wb;
    aa += wa * wa;
    ab += wa * wb;
    bb += wb * wb;
    for (int c = 0; c < 4; ++c) {
      ac[c] += wa * b.texels[i][c];
      bc[c] += wb * b.texels[i][c];
    }
  }
  if (const float det = aa * bb - ab * ab; std::abs(det) > 1e-4f) {
    for (int c = 0; c < 4; ++c) {
      e0[c] = (bb * ac[c] - ab * bc[c]) / det;
      e1[c] = (aa * bc[c] - ab * ac[c]) / det;
    }
    b.set_endpoints(e0, e1);
    b.choose_indices();
  }
  store_block(b, out);
}
}  // namespace bc7
std::size_t bc7_size(std::uint32_t w, std::uint32_t h, std::uint32_t layers) {
  return std::size_t((w + 3) / 4) * ((h + 3) / 4) * layers * 16;
}
void encode_into(std::uint32_t w, std::uint32_t h, std::uint32_t layers,
                 std::span<const std::uint8_t> rgba, std::span<std::uint8_t> output) {
  const unsigned columns = (w + 3) / 4, rows = (h + 3) / 4,
                 total = rows * layers;
  const unsigned workers =
      std::uint64_t(columns) * total <= 256
          ? 1
          : std::clamp(platform::usable_cpu_count() / 2, 1u, 8u);
  std::atomic<unsigned> next{0};
  // Each worker takes the next row of blocks, across all slices.
  auto job = [&] {
    const bool nearest = bc7::nearest_rounding();
    for (unsigned row; (row = next++) < total;) {
      const auto* slice = rgba.data() + std::size_t(row / rows) * w * h * 4;
      auto* out = output.data() + std::size_t(row) * columns * 16;
      for (unsigned x = 0; x < columns; ++x)
        bc7::encode_block(slice, w, h, x, row % rows, out + x * 16, nearest);
    }
  };
  parallel(workers, [&](unsigned) { job(); });
}
// With a 4x4-aligned footprint every BC7 block, including a replicated
// edge, belongs to a single ASTC color. Avoid the RGBA scratch image.
void transcode_solid_astc(AstcFormat format, unsigned w, unsigned h, unsigned layers,
                          const std::uint8_t* src, std::uint8_t* dst) {
  const unsigned dx = format.block_width / 4, dy = format.block_height / 4;
  const unsigned cols = (w + 3) / 4, rows = (h + 3) / 4;
  if (dx == 1 && dy == 1) {
    for (unsigned i = 0; i < cols * rows * layers; ++i, src += 16, dst += 16)
      bc7::store_uniform(src[9], src[11], src[13], src[15], dst);
    return;
  }
  for (unsigned layer = 0; layer < layers; ++layer) {
    for (unsigned y = 0; y < rows; y += dy) {
      for (unsigned x = 0; x < cols; x += dx, src += 16) {
        std::uint8_t block[16];
        bc7::store_uniform(src[9], src[11], src[13], src[15], block);
        for (unsigned i = y; i < std::min(y + dy, rows); ++i)
          for (unsigned j = x; j < std::min(x + dx, cols); ++j)
            std::memcpy(dst + (i * cols + j) * 16, block, 16);
      }
    }
    dst += std::size_t(cols) * rows * 16;
  }
}

// Keep the temporary RGBA pixels bounded, including for large array textures.
// Batch complete layers when they fit. For a larger layer, strip boundaries
// must fall on block rows in both the source and destination.
void transcode_into(std::uint32_t f, std::uint32_t w, std::uint32_t h, std::uint32_t layers,
                    std::span<const std::uint8_t> blocks, std::span<std::uint8_t> output) {
  constexpr std::size_t budget = 8u << 20;
  const auto row = std::size_t(w) * 4;
  const auto plane = row * h;
  AstcFormat format{};
  astc_format(f, format);
  if (format.block_width % 4 == 0 && format.block_height % 4 == 0 &&
      bc7::nearest_rounding() && solid_astc(blocks))
    return transcode_solid_astc(format, w, h, layers, blocks.data(), output.data());
  // At the maximum accepted width (32768), even 64 rows fit. The
  // largest common grid for a supported ASTC footprint is 20 rows.
  const auto grid = std::lcm(format.block_height, 4u);
  const auto rows = plane <= budget ? h : static_cast<unsigned>(budget / row / grid) * grid;
  const auto batch = std::clamp(static_cast<unsigned>(budget / plane), 1u, layers);
  std::vector<std::uint8_t> rgba(row * rows * batch);
  for (unsigned layer = 0; layer < layers; layer += batch) {
    const auto count = std::min(batch, layers - layer);
    for (unsigned y = 0; y < h; y += rows) {
      const auto height = std::min(rows, h - y);
      const auto source_size = astc_size(f, w, height, count);
      const auto dest_size = bc7_size(w, height, count);
      decode_into(f, w, height, count, blocks.first(source_size), rgba);
      encode_into(w, height, count, rgba, output.first(dest_size));
      blocks = blocks.subspan(source_size);
      output = output.subspan(dest_size);
    }
  }
}
// For mostly flat 4x4 images, gather only detailed blocks. A single
// column of blocks decodes to consecutive 64-byte tiles. No neighboring
// block data is needed for these 2D LDR profiles. Keep partial tiles on
// the normal path so edge replication and malformed blocks stay intact.
bool convert_sparse(std::uint32_t f, unsigned w, unsigned h,
                    std::span<const std::uint8_t> blocks, std::uint8_t* out, bool bc7) {
  if ((f != 0x93B0 && f != 0x93D0) || w % 4 || h % 4 ||
      blocks.size() < 128 * 16 || (bc7 && !bc7::nearest_rounding()))
    return false;

  const auto count = blocks.size() / 16;
  // Below two decoder tasks (128 blocks each), compacting a half-full
  // image can cost parallelism. Require more flat blocks for small mips.
  const auto divisor = count < 512 ? 4u : 2u;
  // Reject dense images without a full counting pass. Sample adjacent
  // blocks in each quarter to avoid following just one column.
  unsigned sampled = 0;
  for (unsigned q = 0; q < 4; ++q) {
    const auto* p = blocks.data() + count * q / 4 * 16;
    sampled += !solid_header(p);
    sampled += !solid_header(p + 16);
  }
  if (sampled > 8 / divisor) return false;

  const auto limit = count / divisor;
  std::size_t detail = 0;
  for (std::size_t i = 0; i < count; ++i)
    if (!solid_header(blocks.data() + i * 16) && ++detail > limit) return false;
  if (!detail) return false;

  // Bound scratch to at most 784 KiB even for large arrays.
  constexpr std::size_t batch = 8192;
  const auto capacity = std::min(detail, batch);
  std::vector<std::uint16_t> index(capacity);
  std::vector<std::uint8_t> packed(capacity * 16), pixels(capacity * 64), encoded(bc7 ? capacity * 16 : 0);
  const auto dest = [&](std::size_t i) {
    if (bc7) return out + i * 16;
    // Full block rows continue across layers without padding.
    const auto cols = w / 4;
    return out + (i / cols * w + i % cols) * 16;
  };
  for (std::size_t first = 0; first < count; first += batch) {
    unsigned n = 0;
    const auto end = std::min(first + batch, count);
    for (auto i = first; i < end; ++i) {
      const auto* src = blocks.data() + i * 16;
      if (!solid_header(src)) {
        // Never overrun scratch if the source changed after the count.
        if (n == capacity) return false;
        index[n] = std::uint16_t(i - first);
        std::memcpy(packed.data() + n++ * 16, src, 16);
      } else if (bc7) {
        bc7::store_uniform(src[9], src[11], src[13], src[15], dest(i));
      } else {
        write_tile(src, dest(i), w);
      }
    }
    if (!n) continue;
    decode_into(f, 4, n * 4, 1, std::span(packed).first(n * 16), pixels);
    if (bc7) encode_into(4, n * 4, 1, pixels, encoded);
    for (unsigned j = 0; j < n; ++j) {
      auto* dst = dest(first + index[j]);
      if (bc7)
        std::memcpy(dst, encoded.data() + j * 16, 16);
      else
        for (unsigned y = 0; y < 4; ++y)
          std::memcpy(dst + w * y * 4, pixels.data() + j * 64 + y * 16, 16);
    }
  }
  return true;
}

template <bool share>
auto convert_astc(std::uint32_t f, std::uint32_t w, std::uint32_t h, std::uint32_t layers,
                  std::span<const std::uint8_t> blocks, const std::filesystem::path& directory,
                  bool bc7, Pixels reuse = {}) {
  check_astc_image(f, w, h, layers, blocks);
  std::string key;
  if (!directory.empty()) {
    const auto hash = digest::sha256(blocks);
    key = bc7 ? std::format("astcenc-5.3.0-bc7m6-v1-{}-{}-{}-{}-{}.bc7", f, w, h, layers, hash)
              : std::format("astcenc-5.3.0-u8-v1-{}-{}-{}-{}-{}.rgba", f, w, h, layers, hash);
  }
  const auto size = bc7 ? bc7_size(w, h, layers) : std::size_t(w) * h * layers * 4;
  return cached<share>(directory, key, size, blocks.size(), std::move(reuse), [&](auto& output) {
    if (convert_sparse(f, w, h, blocks, output.data(), bc7)) return;
    if (bc7) transcode_into(f, w, h, layers, blocks, output);
    else decode_into(f, w, h, layers, blocks, output);
  });
}
}  // namespace
std::vector<std::uint8_t> decode_astc(
    std::uint32_t f, std::uint32_t w, std::uint32_t h, std::uint32_t layers,
    std::span<const std::uint8_t> blocks,
    const std::filesystem::path& cache_directory) {
  return convert_astc<false>(f, w, h, layers, blocks, cache_directory, false);
}
std::vector<std::uint8_t> encode_bc7(std::uint32_t w, std::uint32_t h,
                                     std::uint32_t layers,
                                     std::span<const std::uint8_t> rgba) {
  if (!w || !h || !layers ||
      rgba.size() != static_cast<std::size_t>(w) * h * layers * 4)
    throw std::invalid_argument("Invalid RGBA8 image");
  std::vector<std::uint8_t> output(bc7_size(w, h, layers));
  encode_into(w, h, layers, rgba, output);
  return output;
}
std::vector<std::uint8_t> transcode_astc_bc7(
    std::uint32_t f, std::uint32_t w, std::uint32_t h, std::uint32_t layers,
    std::span<const std::uint8_t> blocks,
    const std::filesystem::path& cache_directory) {
  return convert_astc<false>(f, w, h, layers, blocks, cache_directory, true);
}
AstcUpload prepare_astc_upload(
    std::uint32_t f, std::uint32_t w, std::uint32_t h, std::uint32_t layers,
    std::span<const std::uint8_t> blocks, const std::filesystem::path& cache_directory, bool bc7) {
  return convert_astc<true>(f, w, h, layers, blocks, cache_directory, bc7);
}
struct TextureJob {
  std::uint32_t format, width, height, layers;
  Pixels input;
  AstcUpload output;
  std::filesystem::path directory;
  bool bc7;
  std::size_t bytes;
  // queued -> running -> done; a cancelled queued job never runs.
  enum : int { queued, running, done, cancelled };
  std::atomic<int> state{queued};
  std::mutex lock;
  std::condition_variable finished;
};
namespace {
// Detached workers never retain a GL context or share group.
constinit std::atomic<std::uint64_t> completed_jobs{0};
Pixels run_job(TextureJob& job, Pixels reuse = {}) {
  try {
    job.output = convert_astc<true>(job.format, job.width, job.height, job.layers, job.input,
                                    job.directory, job.bc7, std::move(reuse));
  } catch (const std::exception& e) {
    log::error("gles", "ASTC decode failed: {}", e.what());
    job.output.reset();
  }
  auto previous = std::move(job.input);
  {
    std::lock_guard held(job.lock);
    job.state.store(TextureJob::done, std::memory_order_release);
    completed_jobs.fetch_add(1, std::memory_order_release);
  }
  job.finished.notify_all();
  return previous;
}
bool claim(TextureJob& job) {
  int expected = TextureJob::queued;
  return job.state.compare_exchange_strong(expected, TextureJob::running, std::memory_order_acq_rel);
}
// Two threads take jobs in order; each job uses the decoder pool as an upload
// call would, so a large image is not limited to one core.
struct JobQueue {
  std::mutex mutex;
  std::condition_variable ready;
  std::deque<std::shared_ptr<TextureJob>> jobs;
  JobQueue() {
    for (int i = 0; i < 2; ++i)
      std::thread([this] {
        Pixels previous;
        for (;;) {
          std::unique_lock held(mutex);
          // Reuse storage only between adjacent jobs. Idle workers keep
          // no image memory, and large frees stay outside the queue lock.
          if (jobs.empty() && previous.capacity()) {
            held.unlock();
            Pixels().swap(previous);
            continue;
          }
          ready.wait(held, [&] { return !jobs.empty(); });
          auto job = std::move(jobs.front());
          jobs.pop_front();
          held.unlock();
          if (claim(*job)) previous = run_job(*job, std::move(previous));
        }
      }).detach();
  }
};
}  // namespace
std::shared_ptr<TextureJob> start_astc_job(std::uint32_t format, std::uint32_t width, std::uint32_t height,
                                           std::uint32_t layers, std::vector<std::uint8_t> blocks,
                                           std::filesystem::path cache_directory, bool bc7) {
  auto job = std::make_shared<TextureJob>();
  job->format = format;
  job->width = width;
  job->height = height;
  job->layers = layers;
  job->input = std::move(blocks);
  job->directory = std::move(cache_directory);
  job->bc7 = bc7;
  const auto output = bc7 ? bc7_size(width, height, layers) : std::size_t(width) * height * layers * 4;
  job->bytes = std::max(job->input.size(), output);
  // Never destroyed: its threads outlive static destruction.
  static auto* queue = new JobQueue;
  {
    std::lock_guard held(queue->mutex);
    queue->jobs.push_back(job);
  }
  queue->ready.notify_one();
  return job;
}
std::uint64_t astc_job_completions() noexcept {
  return completed_jobs.load(std::memory_order_acquire);
}
bool astc_job_done(const TextureJob& job) noexcept {
  return job.state.load(std::memory_order_acquire) == TextureJob::done;
}
void cancel_astc_job(TextureJob& job) noexcept {
  int expected = TextureJob::queued;
  if (job.state.compare_exchange_strong(expected, TextureJob::cancelled, std::memory_order_acq_rel))
    std::vector<std::uint8_t>().swap(job.input);
}
const std::vector<std::uint8_t>& finish_astc_job(TextureJob& job) {
  if (claim(job)) {
    run_job(job);
  } else {
    std::unique_lock held(job.lock);
    job.finished.wait(held, [&] { return job.state.load(std::memory_order_acquire) != TextureJob::running; });
  }
  static const Pixels empty;
  return job.output ? *job.output : empty;
}
std::size_t astc_job_bytes(const TextureJob& job) noexcept {
  // Keep the same charge at enqueue and retirement, including partial blocks.
  return job.bytes;
}
}  // namespace venture::gfx
