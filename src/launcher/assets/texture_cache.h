#pragma once
#include "common/meta/store.h"
#include "launcher/worker.h"
#include <SDL3/SDL.h>
#include <map>
#include <memory>
#include <set>
#include <vector>
namespace venture::launcher {
class TextureCache {
public:
  TextureCache(SDL_Renderer *renderer, fs::path data,
               std::function<void()> wake);
  ~TextureCache();
  // Mark a cached cover in use, or check for room before looking up its listing.
  bool can_request(std::string_view id);
  // `store_id` names the store listing of an import keyed by its package (a
  // store link): its cover is fetched from there and cached under game.id.
  void request(const meta::Game &game, bool allow_network = true, std::string_view store_id = {});
  // Drops a game's cover so the next request loads it again (its art changed).
  void forget(std::string_view id);
  // Aspect of the level that would be drawn, before upload. The caller
  // can choose a different size for a cropped banner or a centered icon.
  float aspect(std::string_view id, float width) const;
  // The cover to draw `width` pixels wide: the smallest prepared size at least
  // that wide. Only the game page requests the full-resolution version.
  SDL_Texture *get(std::string_view id, float width, bool full_size = false);
  // Heavily blurred, low-resolution version of the cover for ambient
  // backdrops (stretched with linear filtering it reads as a soft blur).
  SDL_Texture *ambient(std::string_view id);
  void drain();
  void end_frame();
  size_t size() const { return covers_.size(); }
  size_t uploaded() const;
  void retry();

private:
  using Texture = std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)>;
  struct Cover;
  void load_full(const std::string &id, std::weak_ptr<Cover> target);
  SDL_Renderer *renderer_;
  fs::path directory_;
  std::map<std::string, std::shared_ptr<Cover>, std::less<>> covers_;
  // A miss stays requested until refresh. Forget removes that marker even
  // for an in-flight read, so its stale completion can be discarded.
  std::set<std::string, std::less<>> requested_, pending_, needs_network_;
  size_t fetching_ = 0;
  std::vector<std::shared_ptr<Cover>> retired_; // destroyed after the frame that drew them
  std::vector<Texture> spare_;
  uint64_t full_use_ = 0, draw_ = 1;
  size_t tile_bytes_ = 0;
  Worker worker_;
};
} // namespace venture::launcher
