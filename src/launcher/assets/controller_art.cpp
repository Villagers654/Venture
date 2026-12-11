// The controller pictures: drawn from WebXR Input Profiles models downloaded
// when first shown (controllers/models.txt), and from the user's installed
// SteamVR render models; both drawn once and cached.
#include "launcher/assets/controller_art.h"
#include "common/digest.h"
#include "common/http/client.h"
#include "common/json.h"
#include "common/log.h"
#include "launcher/assets/render_model.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <condition_variable>
#include <stb_image.h>
#include <stb_image_write.h>
#pragma clang diagnostic ignored "-Wc23-extensions"
namespace venture::launcher::art {
namespace {
constexpr char kModelsText[] = {
#embed "controllers/models.txt"
    , 0};
struct RowSpot { const char* input = nullptr; float x = 0, y = 0; };
// Each controller's view: tools/controller_art's view of the model (and where it shows each input).
struct Row {
  const char* name;
  const char* hand;
  int width, height;
  float side, azimuth, elevation, roll;
  RowSpot spots[12];
};
constexpr Row kRows[] = {
#include "controllers/controller_art.inc"
};
struct ModelRow {
  std::string name, hand, path, sha256, plain;
  const Row* view = nullptr;
};
const std::vector<ModelRow>& model_rows() {
  static const auto rows = [] {
    std::vector<ModelRow> out;
    std::istringstream text(kModelsText);
    for (std::string line; std::getline(text, line);) {
      if (line.empty() || line[0] == '#') continue;
      std::istringstream fields(line);
      ModelRow m;
      fields >> m.name >> m.hand >> m.path >> m.sha256 >> m.plain;
      for (const auto& r : kRows)
        if (m.name == r.name && m.hand == r.hand) m.view = &r;
      if (m.view && m.sha256.size() == 64) out.push_back(std::move(m));
    }
    return out;
  }();
  return rows;
}
const ModelRow* model_row(std::string_view name, std::string_view hand) {
  for (const auto& m : model_rows())
    if (m.name == name && m.hand == hand) return &m;
  return nullptr;
}

std::vector<unsigned char> read_file(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
// The model's bytes: kept in `dir` as <first 16 hex of its SHA-256>.glb,
// downloaded the first time, always checked against models.txt. Empty when it
// cannot be had (no connection).
std::vector<unsigned char> model_bytes(const ModelRow& m, const fs::path& dir) {
  if (dir.empty()) return {};
  const fs::path file = dir / (m.sha256.substr(0, 16) + ".glb");
  if (auto bytes = read_file(file); !bytes.empty() && digest::sha256(bytes) == m.sha256) return bytes;
  try {
    const auto r = http::get_controller_model(m.path);
    std::vector<unsigned char> bytes(r.body.begin(), r.body.end());
    if (r.status != 200 || digest::sha256(bytes) != m.sha256) {
      log::warn("controls", "Controller model {} could not be downloaded (HTTP {})", m.path, r.status);
      return {};
    }
    std::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path part = dir / std::format("{}.{}.part", file.filename().string(), m.hand);
    if (std::ofstream out(part, std::ios::binary); out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size())))
      out.close(), fs::rename(part, file, ec);
    if (ec) fs::remove(part, ec);
    return bytes;
  } catch (const std::exception& e) {
    log::warn("controls", "Controller model {} could not be downloaded: {}", m.path, e.what());
    return {};
  }
}
}  // namespace

struct SceneSource {
  std::function<std::array<ScenePtr, 2>()> load;
  std::once_flag once;
  std::array<ScenePtr, 2> scenes;
  ScenePtr get(bool right) {
    std::call_once(once, [&] { scenes = load(); });
    return scenes[right ? 1 : 0];
  }
};

namespace {
// The scene of each WebXR model, shared by its picture and by installed models that borrow its inputs.
std::shared_ptr<SceneSource> model_source(const ModelRow& m, const fs::path& models) {
  static std::mutex lock;
  static std::map<std::string, std::shared_ptr<SceneSource>, std::less<>> sources;
  std::lock_guard guard(lock);
  auto& source = sources[m.name + "|" + m.hand];
  if (!source) {
    source = std::make_shared<SceneSource>();
    source->load = [&m, models] {
      std::array<ScenePtr, 2> out;
      const auto bytes = model_bytes(m, models);
      if (bytes.empty()) return out;
      const Row& row = *m.view;
      std::vector<Spot2> spots;
      for (const auto& sp : row.spots)
        if (sp.input) spots.push_back({sp.input, sp.x, sp.y});
      out[m.hand == "right" ? 1 : 0] =
          bundled_scene(bytes, row.side, row.azimuth, row.elevation, row.roll, row.height, spots, m.plain);
      return out;
    };
  }
  return source;
}
}  // namespace

namespace {
// Bumped when the drawing changes, so cached pictures are drawn again.
constexpr int kDrawVersion = 5;
constexpr int kDrawHeight = 720;
using Pair = std::array<std::unique_ptr<Image>, 2>;

std::unique_ptr<Image> load_cached(const fs::path& png, const fs::path& spots) {
  std::ifstream in(spots, std::ios::binary), picture(png, std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(in)), {});
  const std::string bytes((std::istreambuf_iterator<char>(picture)), {});
  const Json j = Json::parse(text, nullptr, false);
  if (j.is_discarded() || !j.is_object() || bytes.empty()) return nullptr;
  int w = 0, h = 0, n = 0;
  unsigned char* pixels =
      stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), int(bytes.size()), &w, &h, &n, 4);
  if (!pixels) return nullptr;
  auto image = std::make_unique<Image>();
  image->width = w, image->height = h;
  image->rgba.assign(pixels, pixels + size_t(w) * h * 4);
  stbi_image_free(pixels);
  for (const auto& [input, at] : j.items())
    if (at.is_array() && at.size() == 2) image->spots.push_back({input, at[0].get<float>(), at[1].get<float>()});
  return image;
}

void save(const Image& image, const fs::path& png, const fs::path& spots) {
  Json j = Json::object();
  for (const auto& sp : image.spots) j[sp.input] = {sp.x, sp.y};
  std::ofstream out(png, std::ios::binary);
  const auto write = [](void* stream, void* data, int size) {
    static_cast<std::ofstream*>(stream)->write(static_cast<const char*>(data), size);
  };
  if (out && stbi_write_png_to_func(write, &out, image.width, image.height, 4, image.rgba.data(), image.width * 4)) {
    out.close();
    if (out) std::ofstream(spots, std::ios::binary) << j.dump();
  }
}

// `scene` drawn unturned, as a picture with its inputs' positions.
std::unique_ptr<Image> picture_of(const Scene& scene) {
  Shot d = draw(scene, Turn{}, 1, 2, true);
  auto image = std::make_unique<Image>();
  image->width = d.width, image->height = d.height;
  image->rgba = std::move(d.rgba);
  for (auto& a : d.anchors) image->spots.push_back({a.input, a.x, a.y});
  return image;
}

// The picture of WebXR model `m` (read from store.pictures when drawn before).
std::unique_ptr<Image> draw_model(const ModelRow& m, const Store& store) {
  const size_t key = std::hash<std::string>{}(std::format("{}|{}|{}", m.sha256, kDrawVersion, m.plain));
  const fs::path png = store.pictures / std::format("webxr-{}-{}-{:016x}.png", m.name, m.hand, key);
  const fs::path spots = store.pictures / std::format("webxr-{}-{}-{:016x}.json", m.name, m.hand, key);
  auto source = model_source(m, store.models);
  std::unique_ptr<Image> image = store.pictures.empty() ? nullptr : load_cached(png, spots);
  if (!image) {
    const ScenePtr scene = source->get(m.hand == "right");
    if (!scene) return nullptr;
    image = picture_of(*scene);
    if (!store.pictures.empty()) {
      std::error_code ec;
      fs::create_directories(store.pictures, ec);
      save(*image, png, spots);
    }
  }
  image->name = m.name;
  image->hand = m.hand;
  image->source = std::move(source);
  return image;
}

// Both hands of the first installed model of `models` (space separated, in order
// of preference), drawn as a matched pair (or read from the cache). Inputs the
// installed model has no part for (a Touch thumbrest) come from the WebXR model
// `art` of the same controller, when there is one.
Pair draw_installed(const std::string& models, const std::string& art, const Store& store) {
  const fs::path& cache = store.pictures;
  std::optional<fs::path> left, right;
  std::string model;
  for (size_t at = 0; at < models.size() && !left;) {
    const size_t end = std::min(models.find(' ', at), models.size());
    model = models.substr(at, end - at);
    at = end + 1;
    if (model.empty()) continue;
    left = find_render_model(model + "_left"), right = find_render_model(model + "_right");
    if (!left || !right) left = right = find_render_model(model);
  }
  if (!left) return {};
  std::error_code ec;
  std::string stamp;
  for (const auto& dir : {*left, *right}) {
    const std::string name = paths::utf8(dir.filename());
    stamp += std::format("{}|{}|", paths::utf8(dir),
                         fs::last_write_time(dir / (name + ".json"), ec).time_since_epoch().count());
  }
  const size_t key = std::hash<std::string>{}(std::format("{}{}|{}", stamp, kDrawVersion, art));
  Pair pair;
  std::array<fs::path, 2> png, spots;
  for (int hand = 0; hand < 2; ++hand) {
    const char* side = hand ? "right" : "left";
    png[hand] = cache / std::format("{}-{}-{:016x}.png", model, side, key);
    spots[hand] = cache / std::format("{}-{}-{:016x}.json", model, side, key);
    pair[hand] = load_cached(png[hand], spots[hand]);
  }
  // The models load again only when the player turns one (cached pictures skip them).
  auto source = std::make_shared<SceneSource>();
  source->load = [l = *left, r = *right, art, models = store.models] {
    auto scenes = installed_pair(l, r, View{}, kDrawHeight);
    if (!scenes) return std::array<ScenePtr, 2>{};
    for (int hand = 0; hand < 2; ++hand)
      if (const ModelRow* m = art.empty() ? nullptr : model_row(art, hand ? "right" : "left"))
        if (const ScenePtr donor = model_source(*m, models)->get(hand == 1))
          (*scenes)[size_t(hand)] = with_points_from((*scenes)[size_t(hand)], *donor);
    return *scenes;
  };
  if (!pair[0] || !pair[1]) {
    const ScenePtr scenes[2] = {source->get(false), source->get(true)};
    if (!scenes[0] || !scenes[1]) return {};
    fs::create_directories(cache, ec);
    for (int hand = 0; hand < 2; ++hand) {
      pair[hand] = picture_of(*scenes[hand]);
      save(*pair[hand], png[hand], spots[hand]);
    }
  }
  for (int hand = 0; hand < 2; ++hand) {
    pair[hand]->source = source;
    pair[hand]->name = model;
    pair[hand]->hand = hand ? "right" : "left";
    pair[hand]->installed = true;
  }
  return pair;
}

struct Installed {
  std::future<Pair> job;
  Pair images;
  bool done = false;
};
struct Drawn {
  std::future<std::unique_ptr<Image>> job;
  std::unique_ptr<Image> image;
  bool done = false;
};
}  // namespace

const Image* controller(std::string_view name, std::string_view hand, const Store& store,
                        const std::function<void()>& wake, bool* pending) {
  static std::mutex lock;
  static std::map<std::string, Drawn, std::less<>> drawings;
  if (pending) *pending = false;
  const ModelRow* m = model_row(name, hand);
  if (!m) return nullptr;
  std::lock_guard guard(lock);
  auto& d = drawings[std::format("{}|{}", name, hand)];
  if (!d.done && !d.job.valid())
    d.job = std::async(std::launch::async, [m, store, wake] {
      auto image = draw_model(*m, store);
      if (wake) wake();
      return image;
    });
  if (!d.done && d.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    d.image = d.job.get();
    d.done = true;
  }
  if (pending) *pending = !d.done;
  return d.image.get();
}

const Image* installed_controller(std::string_view model, std::string_view art, std::string_view hand,
                                  const Store& store, const std::function<void()>& wake, bool* pending) {
  static std::mutex lock;
  static std::map<std::string, Installed, std::less<>> drawings;
  if (pending) *pending = false;
  if (model.empty()) return nullptr;
  std::lock_guard guard(lock);
  auto& d = drawings[std::format("{}|{}", model, art)];
  if (!d.done && !d.job.valid())
    d.job = std::async(std::launch::async, [m = std::string(model), a = std::string(art), store, wake] {
      auto pair = draw_installed(m, a, store);
      if (wake) wake();
      return pair;
    });
  if (!d.done && d.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    d.images = d.job.get();
    d.done = true;
  }
  if (pending) *pending = !d.done;
  return d.images[hand == "right" ? 1 : 0].get();
}

namespace {
// The turntable: one background thread draws the newest request of each picture.
struct Turntable {
  struct Request {
    Turn turn;
    float scale = 1;
    int ss = 1;
    bool load_only = false;
  };
  struct Result {
    Turn turn;
    float scale = 0;
    int ss = 0;
    std::shared_ptr<const Shot> shot;
  };
  std::mutex lock;
  std::condition_variable wakeup;
  std::map<const Image*, Request> pending;
  std::map<const Image*, Result> done;
  std::function<void()> wake;
  bool started = false;

  void start() {
    if (std::exchange(started, true)) return;
    std::thread([this] {
      std::unique_lock guard(lock);
      for (;;) {
        wakeup.wait(guard, [&] { return !pending.empty(); });
        auto it = pending.begin();
        const Image* image = it->first;
        const Request job = it->second;
        pending.erase(it);
        auto notify = wake;
        guard.unlock();
        std::shared_ptr<const Shot> shot;
        if (ScenePtr scene = image->source->get(image->hand == "right"); scene && !job.load_only)
          shot = std::make_shared<const Shot>(draw(*scene, job.turn, job.scale, job.ss));
        guard.lock();
        if (shot) done[image] = {job.turn, job.scale, job.ss, std::move(shot)};
        if (notify && shot) {
          guard.unlock();
          notify();
          guard.lock();
        }
      }
    }).detach();
  }
};
Turntable& turntable() {
  static auto* t = new Turntable;  // its thread outlives static destruction
  return *t;
}
}  // namespace

ScenePtr scene_of(const Image& image) { return image.source ? image.source->get(image.hand == "right") : nullptr; }

void prepare_turn(const Image& image, const std::function<void()>& wake) {
  if (!image.source) return;
  auto& t = turntable();
  std::lock_guard guard(t.lock);
  static std::set<const Image*> asked;
  if (!asked.insert(&image).second) return;
  t.wake = wake;
  t.start();
  if (!t.pending.contains(&image)) t.pending[&image] = {Turn{}, 1, 1, true};
  t.wakeup.notify_one();
}

std::shared_ptr<const Shot> turned(const Image& image, const Turn& turn, float scale, bool sharp,
                                   const std::function<void()>& wake) {
  if (!image.source) return nullptr;
  auto& t = turntable();
  std::lock_guard guard(t.lock);
  t.wake = wake;
  t.start();
  const int ss = sharp ? 3 : 1;
  auto it = t.done.find(&image);
  const bool current = it != t.done.end() && it->second.turn == turn && it->second.ss >= ss &&
                       std::abs(it->second.scale - scale) <= 0.03f * scale;
  if (!current) {
    auto& job = t.pending[&image];
    job = {turn, scale, ss, false};
    t.wakeup.notify_one();
  }
  return it == t.done.end() ? nullptr : it->second.shot;
}

}  // namespace venture::launcher::art
