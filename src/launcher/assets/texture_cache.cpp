#include "launcher/assets/texture_cache.h"
#include "common/log.h"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_MAX_DIMENSIONS 8192
#if defined(__ARM_NEON) && !defined(STBI_NEON)
#define STBI_NEON
#endif
#include <stb_image.h>
#include <webp/decode.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <thread>
#include <vector>
namespace venture::launcher {
namespace {
// The prepared sizes: the widest is enough for a library tile on a 2x
// display; the full cover is only kept for the games last viewed.
constexpr int kTileWidth = 640, kSmallestWidth = 160, kFullWidth = 2560;
constexpr size_t kFullCovers = 2;
// Enough for about a hundred 640x360 covers and their smaller levels.
// The current viewport always fits, even on a very large display.
constexpr size_t kTileBudget = 128 * 1024 * 1024;
constexpr size_t kPendingCovers = 16, kSpareTextures = 12;
// Leave capacity for the UI on small CPUs. At least one worker is always
// available for reading cached files, even with slow store requests.
const unsigned kCoverWorkers = std::clamp(std::thread::hardware_concurrency() / 2, 2u, 4u);
// Graph's hero banner is 3.33:1; the store's landscape cover is 16:9.
bool banner(int w, int h) { return h > 0 && w > h * 2.4; }

bool recent_miss(const fs::path &file) {
  std::error_code ec;
  auto checked = fs::last_write_time(file, ec);
  return !ec && fs::file_time_type::clock::now() - checked < std::chrono::hours(24 * 7);
}

struct Image {
  std::shared_ptr<uint8_t[]> rgba;
  int w = 0, h = 0;
  size_t bytes() const { return size_t(w) * h * 4; }
};

bool is_webp(const std::string &bytes) {
  return bytes.size() >= 12 && bytes.compare(0, 4, "RIFF") == 0 &&
         bytes.compare(8, 4, "WEBP") == 0;
}
bool info(const std::string &bytes, int &w, int &h) {
  int c = 0;
  const auto *encoded = reinterpret_cast<const uint8_t *>(bytes.data());
  bool valid = is_webp(bytes)
                   ? WebPGetInfo(encoded, bytes.size(), &w, &h)
                   : stbi_info_from_memory(encoded, int(bytes.size()), &w, &h, &c);
  return valid && w > 0 && h > 0 && uint64_t(w) * h <= 32 * 1024 * 1024;
}

Image decode(const std::string &bytes) {
  int w = 0, h = 0, c = 0;
  if (!info(bytes, w, h))
    throw std::runtime_error("Artwork has an unsupported format or dimensions.");
  const auto *encoded = reinterpret_cast<const uint8_t *>(bytes.data());
  bool webp = is_webp(bytes);
  uint8_t *pixels = webp ? WebPDecodeRGBA(encoded, bytes.size(), &w, &h)
                         : stbi_load_from_memory(encoded, int(bytes.size()), &w, &h, &c, 4);
  if (!pixels)
    throw std::runtime_error("Could not decode the cover image.");
  // Keep the decoder's allocation until the last level using it is uploaded.
  return {std::shared_ptr<uint8_t[]>(pixels, webp ? WebPFree : stbi_image_free), w, h};
}

// Area-average resampling in linear light: every source pixel contributes by
// the share of it an output pixel covers, so fine detail averages out instead
// of aliasing the way a bilinear shrink does.
struct Tap {
  int index;
  float weight;
};
std::vector<std::vector<Tap>> taps(int n, int dn) {
  std::vector<std::vector<Tap>> out(dn);
  double scale = double(n) / dn;
  for (int i = 0; i < dn; ++i) {
    double a = i * scale, b = (i + 1) * scale;
    for (int j = int(a); j < std::min(n, int(std::ceil(b))); ++j) {
      double cover = std::min(b, j + 1.0) - std::max(a, double(j));
      if (cover > 1e-6)
        out[i].push_back({j, float(cover / scale)});
    }
  }
  return out;
}
const std::array<float, 256> &to_linear() {
  static const auto table = [] {
    std::array<float, 256> t{};
    for (int i = 0; i < 256; ++i) {
      float c = i / 255.f;
      t[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }
    return t;
  }();
  return table;
}
uint8_t to_srgb(float l) {
  static const auto table = [] {
    std::array<uint8_t, 4097> t{};
    for (int i = 0; i <= 4096; ++i) {
      float c = i / 4096.f;
      c = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f;
      t[i] = uint8_t(std::clamp(c * 255.f + 0.5f, 0.f, 255.f));
    }
    return t;
  }();
  return table[size_t(std::clamp(l, 0.f, 1.f) * 4096.f + 0.5f)];
}
// Mip levels and common cover sizes shrink by an integer factor.
// Accumulate each box directly, with the same linear-light weights as the
// general filter, without allocating taps or a full intermediate image.
template <int N> Image reduce(const Image &src) {
  const int w = src.w / N, h = src.h / N;
  Image out{std::make_shared_for_overwrite<uint8_t[]>(size_t(w) * h * 4), w, h};
  const auto &lin = to_linear();
  // For powers of two the weights are exact, so one final division gives
  // the same result. For thirds preserve the general filter's rounding.
  constexpr bool exact = (N & (N - 1)) == 0;
  constexpr float weight = exact ? 1.f : 1.f / N;
  constexpr float scale = exact ? 1.f / (N * N) : 1.f;
  uint8_t *d = out.rgba.get();
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x, d += 4) {
      float acc[4] = {};
      for (int j = 0; j < N; ++j) {
        const auto *p = src.rgba.get() + (size_t(y * N + j) * src.w + x * N) * 4;
        float row[4] = {};
        for (int i = 0; i < N; ++i, p += 4) {
          row[0] += lin[p[0]] * weight;
          row[1] += lin[p[1]] * weight;
          row[2] += lin[p[2]] * weight;
          row[3] += p[3] * weight;
        }
        for (int k = 0; k < 4; ++k) acc[k] += row[k] * weight;
      }
      for (int k = 0; k < 3; ++k) d[k] = to_srgb(acc[k] * scale);
      d[3] = uint8_t(std::clamp(acc[3] * scale + 0.5f, 0.f, 255.f));
    }
  return out;
}
Image resample(const Image &src, int dw, int dh) {
  if (dw == src.w && dh == src.h) return src;
  if (dw * 2 == src.w && dh * 2 == src.h) return reduce<2>(src);
  if (dw * 3 == src.w && dh * 3 == src.h) return reduce<3>(src);
  if (dw * 4 == src.w && dh * 4 == src.h) return reduce<4>(src);
  const auto &lin = to_linear();
  Image out{std::make_shared_for_overwrite<uint8_t[]>(size_t(dw) * dh * 4), dw, dh};
  const uint8_t *s = src.rgba.get();
  uint8_t *d = out.rgba.get();
  auto tx = taps(src.w, dw), ty = taps(src.h, dh);
  auto rows = std::make_unique_for_overwrite<float[]>(size_t(dw) * src.h * 4);
  for (int y = 0; y < src.h; ++y)
    for (int x = 0; x < dw; ++x) {
      float acc[4] = {};
      for (auto [j, wgt] : tx[x]) {
        const uint8_t *p = s + (size_t(y) * src.w + j) * 4;
        acc[0] += lin[p[0]] * wgt;
        acc[1] += lin[p[1]] * wgt;
        acc[2] += lin[p[2]] * wgt;
        acc[3] += p[3] * wgt;
      }
      std::copy(acc, acc + 4, &rows[(size_t(y) * dw + x) * 4]);
    }
  for (int y = 0; y < dh; ++y)
    for (int x = 0; x < dw; ++x) {
      float acc[4] = {};
      for (auto [j, wgt] : ty[y]) {
        const float *p = &rows[(size_t(j) * dw + x) * 4];
        for (int k = 0; k < 4; ++k)
          acc[k] += p[k] * wgt;
      }
      uint8_t *q = d + (size_t(y) * dw + x) * 4;
      q[0] = to_srgb(acc[0]);
      q[1] = to_srgb(acc[1]);
      q[2] = to_srgb(acc[2]);
      q[3] = uint8_t(std::clamp(acc[3] + 0.5f, 0.f, 255.f));
    }
  return out;
}
Image fit_width(const Image &src, int width) {
  if (src.w <= width)
    return src;
  return resample(src, width, std::max(1, int(std::lround(double(src.h) * width / src.w))));
}

SDL_Texture *upload(SDL_Renderer *renderer, const Image &image) {
  SDL_Surface *surface = SDL_CreateSurfaceFrom(image.w, image.h, SDL_PIXELFORMAT_RGBA32,
                                               image.rgba.get(), image.w * 4);
  if (!surface)
    return nullptr;
  SDL_Texture *texture = SDL_CreateTextureFromSurface(renderer, surface);
  SDL_DestroySurface(surface);
  if (texture)
    SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
  return texture;
}

// Box-downsample to a tiny image and blur it; stretched back up with linear
// filtering this gives a cheap, smooth "frosted" backdrop.
Image blurred_thumbnail(const Image &src, int out_w, int out_h) {
  const int w = src.w, h = src.h;
  std::vector<float> acc(size_t(out_w) * out_h * 4, 0.f);
  std::vector<float> count(size_t(out_w) * out_h, 0.f);
  for (int y = 0; y < h; ++y) {
    int oy = y * out_h / h;
    const auto *p = src.rgba.get() + size_t(y) * w * 4;
    int x = 0;
    for (int ox = 0; ox < out_w; ++ox) {
      // Compute the span once per output column instead of dividing per pixel.
      const int end = ((ox + 1) * w + out_w - 1) / out_w;
      size_t o = size_t(oy) * out_w + ox;
      count[o] += float(end - x);
      int sum[4] = {};
      for (; x < end; ++x, p += 4)
        for (int k = 0; k < 4; ++k) sum[k] += p[k];
      for (int k = 0; k < 4; ++k) acc[o * 4 + k] += sum[k];
    }
  }
  for (size_t i = 0; i < count.size(); ++i)
    for (int k = 0; k < 4; ++k)
      acc[i * 4 + k] /= std::max(1.f, count[i]);
  std::vector<float> tmp(acc.size());
  for (int pass = 0; pass < 3; ++pass) {
    for (int y = 0; y < out_h; ++y)
      for (int x = 0; x < out_w; ++x)
        for (int k = 0; k < 4; ++k) {
          float sum = 0;
          int n = 0;
          for (int d = -2; d <= 2; ++d) {
            int xx = std::clamp(x + d, 0, out_w - 1);
            sum += acc[(size_t(y) * out_w + xx) * 4 + k];
            ++n;
          }
          tmp[(size_t(y) * out_w + x) * 4 + k] = sum / n;
        }
    for (int y = 0; y < out_h; ++y)
      for (int x = 0; x < out_w; ++x)
        for (int k = 0; k < 4; ++k) {
          float sum = 0;
          int n = 0;
          for (int d = -2; d <= 2; ++d) {
            int yy = std::clamp(y + d, 0, out_h - 1);
            sum += tmp[(size_t(yy) * out_w + x) * 4 + k];
            ++n;
          }
          acc[(size_t(y) * out_w + x) * 4 + k] = sum / n;
        }
  }
  Image out{std::make_shared_for_overwrite<uint8_t[]>(acc.size()), out_w, out_h};
  for (size_t i = 0; i < acc.size(); ++i)
    out.rgba[i] = uint8_t(std::clamp(acc[i], 0.f, 255.f));
  return out;
}
} // namespace
// CPU levels are prepared together, but a tile normally uses just one of
// them. Upload a level on its first draw and release its pixel buffer then.
struct TextureCache::Cover {
  fs::path file;
  struct Level {
    Image image;
    Texture texture{nullptr, SDL_DestroyTexture};
    SDL_Texture *get(TextureCache &cache) {
      if (image.rgba) {
        auto it = std::ranges::find_if(cache.spare_, [&](const Texture &t) {
          return t->w == image.w && t->h == image.h;
        });
        if (it != cache.spare_.end()) {
          texture = std::move(*it);
          cache.spare_.erase(it);
          if (!SDL_UpdateTexture(texture.get(), nullptr, image.rgba.get(), image.w * 4))
            texture.reset();
        }
        if (!texture) texture.reset(upload(cache.renderer_, image));
        image.rgba.reset();
      }
      return texture.get();
    }
  };
  std::vector<Level> levels; // widest first
  size_t level_for(float width) const {
    size_t index = levels.size() - 1;
    while (index && levels[index].image.w < width) --index;
    return index;
  }
  Level ambient;
  int source_width = 0;
  Texture full{nullptr, SDL_DestroyTexture};
  bool full_requested = false;
  uint64_t used = 0, last_draw = 0;
  size_t bytes = 0;
};
TextureCache::TextureCache(SDL_Renderer *r, std::function<void()> wake)
    : renderer_(r), worker_(std::move(wake), kCoverWorkers) {}
TextureCache::~TextureCache() { worker_.stop(); }
size_t TextureCache::uploaded() const {
  return std::ranges::count_if(covers_, [](const auto &entry) {
    return std::ranges::any_of(entry.second->levels, [](const auto &level) { return bool(level.texture); });
  });
}
SDL_Texture *TextureCache::ambient(std::string_view id) {
  auto i = covers_.find(id);
  if (i == covers_.end()) return nullptr;
  i->second->last_draw = draw_;
  return i->second->ambient.get(*this);
}
float TextureCache::aspect(std::string_view id, float width) const {
  auto it = covers_.find(id);
  if (it == covers_.end()) return 0;
  const Cover &c = *it->second;
  if (c.full && width > c.levels.front().image.w * 1.05f)
    return float(c.full->w) / c.full->h;
  const auto &image = c.levels[c.level_for(width)].image;
  return float(image.w) / image.h;
}
SDL_Texture *TextureCache::get(std::string_view id, float width, bool full_size) {
  auto i = covers_.find(id);
  if (i == covers_.end())
    return nullptr;
  Cover &c = *i->second;
  c.last_draw = draw_;
  const int widest = c.levels.front().image.w;
  if (width > widest * 1.05f && c.source_width > widest) {
    if (c.full) {
      c.used = ++full_use_;
      return c.full.get();
    }
    if (full_size && !c.full_requested) {
      c.full_requested = true;
      load_full(i->first, i->second);
    }
  }
  if (auto *texture = c.levels[c.level_for(width)].get(*this)) return texture;
  // A failed upload can still fall back to another prepared level.
  for (auto &level : c.levels)
    if (auto *texture = level.get(*this)) return texture;
  return nullptr;
}
void TextureCache::load_full(const std::string &id, const std::shared_ptr<Cover> &cover) {
  worker_.submit([this, id, file = cover->file, target = std::weak_ptr(cover)](std::stop_token) -> Worker::Completion {
    try {
      auto image = fit_width(decode(paths::read(file, 20 * 1024 * 1024)), kFullWidth);
      return [this, target, image] {
        auto cover = target.lock();
        if (!cover) return; // evicted or replaced while decoding
        cover->full.reset(upload(renderer_, image));
        cover->used = ++full_use_;
        // Only the covers of the last few game pages stay at full size.
        std::vector<Cover *> full;
        for (auto &[key, c] : covers_)
          if (c->full) full.push_back(c.get());
        std::ranges::sort(full, {}, &Cover::used);
        for (size_t k = 0; k + kFullCovers < full.size(); ++k) {
          full[k]->full.reset();
          full[k]->full_requested = false;
        }
      };
    } catch (...) {
      log::warn("artwork", "Could not load the full cover for application {}.", id);
      return {};
    }
  });
}
void TextureCache::drain() {
  // SDL's Vulkan renderer submits a batch on texture destruction. Reuse a
  // bounded set of matching allocations after presenting the previous frame.
  // Twelve 640x360 RGBA textures add at most 10.55 MiB to the tile budget.
  auto recycle = [&](Texture &t) {
    if (t && t->format == SDL_PIXELFORMAT_RGBA32 && t->w * t->h <= kTileWidth * kTileWidth * 9 / 16) {
      if (spare_.size() == kSpareTextures) spare_.erase(spare_.begin());
      spare_.push_back(std::move(t));
    }
  };
  for (auto &cover : retired_) {
    for (auto &level : cover->levels) recycle(level.texture);
    recycle(cover->ambient.texture);
  }
  retired_.clear();
  worker_.drain();
}
void TextureCache::end_frame() {
  if (tile_bytes_ > kTileBudget) {
    std::vector<std::pair<uint64_t, std::string_view>> old;
    for (const auto &[id, c] : covers_)
      if (c->last_draw != draw_)
        old.emplace_back(c->last_draw, id);
    std::ranges::sort(old);
    for (auto [last_draw, id] : old) {
      if (tile_bytes_ <= kTileBudget) break;
      forget(id);
    }
  }
  ++draw_;
}
void TextureCache::forget(std::string_view id) {
  const std::string key(id);
  if (auto c = covers_.find(key); c != covers_.end()) {
    tile_bytes_ -= c->second->bytes;
    retired_.push_back(std::move(c->second));
    covers_.erase(c);
  }
  requested_.erase(key);
  needs_network_.erase(key);
}
void TextureCache::retry() {
  // Retry misses on refresh without submitting two reads of the same file.
  std::erase_if(requested_, [&](const auto &id) { return !pending_.contains(id); });
}
bool TextureCache::can_request(std::string_view id) {
  if (auto it = covers_.find(id); it != covers_.end()) {
    it->second->last_draw = draw_; // The grid may be prefetching this row.
    return false;
  }
  // A fast scroll should not leave hundreds of decodes ahead of the new
  // viewport. Each completion wakes the UI to request the next visible tiles.
  if (pending_.size() >= kPendingCovers || requested_.contains(id) || pending_.contains(id))
    return false;
  return fetching_ < kCoverWorkers / 2 || !needs_network_.contains(id);
}
void TextureCache::request(const meta::Game &game, const fs::path &directory, bool allow_network,
                           std::string_view store_id) {
  // A Meta app id, or an import's package whose cover came from its APK or,
  // linked to its store listing, from the store.
  if (!can_request(game.id)) return;
  const bool listed = digits(game.id, 5);
  if (!listed && !paths::safe_package(game.id)) return;
  const std::string source = listed ? game.id : digits(store_id, 5) ? std::string(store_id) : std::string();
  requested_.insert(game.id);
  pending_.insert(game.id);
  allow_network = allow_network && !source.empty();
  const bool network_slot = needs_network_.erase(game.id) && allow_network;
  if (network_slot) ++fetching_;
  worker_.submit([this, id = game.id, image_uri = game.image, source, directory,
                  allow_network, network_slot](std::stop_token stop) -> Worker::Completion {
    auto finish = [this, id, network_slot] {
      pending_.erase(id);
      if (network_slot) --fetching_;
    };
    try {
      auto file = directory / (id + ".image");
      std::string bytes;
      int w = 0, h = 0;
      if (fs::exists(file))
        bytes = paths::read(file, 20 * 1024 * 1024);
      // Earlier versions cached Graph's wide hero banner, which a 16:9 tile
      // crops. Fetch the landscape cover; the banner stays as Steam's hero.
      const bool wide = allow_network && !bytes.empty() && info(bytes, w, h) && banner(w, h);
      if (allow_network && (bytes.empty() || wide) && !network_slot) {
        // Ask for a network slot on the next draw, only if the cover is
        // still wanted. Never queue a long line of offscreen downloads.
        return [this, id] {
          pending_.erase(id);
          if (requested_.erase(id)) needs_network_.insert(id);
        };
      }
      // A page without a cover is asked again after a week.
      if (network_slot && (bytes.empty() || wide) && !recent_miss(directory / (id + ".nocover"))) {
        try {
          auto uri = meta::Store({}, stop).cover(source);
          std::string fresh = uri.empty() ? std::string() : http::get_image(uri, stop);
          int fw = 0, fh = 0;
          if (!fresh.empty() && info(fresh, fw, fh) && !banner(fw, fh)) {
            if (wide && !fs::exists(directory / (id + "_hero.image")))
              paths::atomic_write(directory / (id + "_hero.image"), bytes);
            paths::atomic_write(file, fresh);
            bytes = std::move(fresh);
          } else if (uri.empty()) {
            paths::atomic_write(directory / (id + ".nocover"), "");
          }
        } catch (...) {
          if (stop.stop_requested())
            return finish;
          log::warn("artwork", "No store cover for application {}.", id);
        }
      }
      const bool fetch = bytes.empty();
      if (fetch) {
        if (!network_slot)
          return finish;
        auto uri = image_uri;
        if (uri.empty())
          uri = meta::Store({}, stop).artwork(source).image;
        if (uri.empty())
          return finish;
        bytes = http::get_image(uri, stop);
      }
      auto image = decode(bytes);
      if (fetch) paths::atomic_write(file, bytes); // cache only after validation
      auto cover = std::make_shared<Cover>();
      cover->file = file;
      cover->source_width = image.w;
      auto level = fit_width(image, kTileWidth);
      for (;;) {
        cover->bytes += level.bytes();
        cover->levels.push_back({std::move(level)});
        const auto &last = cover->levels.back().image;
        if (last.w / 2 < kSmallestWidth) break;
        level = resample(last, last.w / 2, std::max(1, last.h / 2));
      }
      cover->ambient.image = blurred_thumbnail(image, 48, 27);
      cover->bytes += cover->ambient.image.bytes();
      return [this, id, cover, finish] {
        finish();
        if (!requested_.erase(id)) return; // forgotten while decoding
        tile_bytes_ += cover->bytes;
        covers_.emplace(id, cover);
      };
    } catch (const std::runtime_error &e) {
      log::warn("artwork", "Application {}: {}", id, e.what());
      return finish;
    } catch (...) {
      log::warn("artwork", "Could not load artwork for application {}.", id);
      return finish;
    }
  });
}
} // namespace venture::launcher
