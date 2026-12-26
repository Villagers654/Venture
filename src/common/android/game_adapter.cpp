#include "common/android/game_adapter.h"

#include "common/android/archive.h"
#include "common/android/dex.h"
#include "common/android/elf.h"
#include "common/android/pico_hands.h"
#include "common/android/pico_scene.h"
#include "common/android/pico_surface.h"
#include "common/json.h"
#include "common/log.h"

#include <algorithm>
#include <fstream>
#include <optional>
#include <set>
#include <stdexcept>

namespace venture::android {
namespace {
constexpr std::string_view kArm64 = "arm64-v8a", kArm32 = "armeabi-v7a";
constexpr std::uint64_t kDexLimit = 512ull << 20;

[[noreturn]] void fail(const std::string& what) { throw std::runtime_error(what); }

}  // namespace

std::string next_dex_name(std::span<const std::string> entries) {
  std::set<std::string> taken(entries.begin(), entries.end());
  if (!taken.contains("classes.dex")) return "classes.dex";
  for (int n = 2;; ++n)
    if (auto name = "classes" + std::to_string(n) + ".dex"; !taken.contains(name)) return name;
}

std::vector<std::uint8_t> named_alias(std::span<const std::uint8_t> stub, std::string_view soname) {
  const auto placeholder = elf::soname(stub);
  if (placeholder.empty()) fail("The Platform alias library has no soname.");
  if (soname.empty() || soname.size() > placeholder.size()) fail("Library name too long for an alias: " + std::string(soname));
  std::string needle = placeholder;
  needle.push_back('\0');
  std::vector<std::uint8_t> out(stub.begin(), stub.end());
  const auto at = std::search(out.begin(), out.end(), needle.begin(), needle.end());
  if (at == out.end() || std::search(at + 1, out.end(), needle.begin(), needle.end()) != out.end())
    fail("The Platform alias library's soname is not unique.");
  std::fill(at, at + std::ptrdiff_t(placeholder.size()), std::uint8_t(0));
  std::copy(soname.begin(), soname.end(), at);
  return out;
}

static ApkEdit assemble(const fs::path& game, const native_host::Plan& plan, const fs::path& venture_apk,
                        const fs::path& work, const std::string& player, std::string_view sha256) {
  if (!plan.blockers.empty()) fail(plan.blockers.front());
  if ((!plan.replace.empty() || plan.quest_layer) && plan.abi != kArm64 && plan.abi != kArm32)
    fail("Venture's libraries for headsets are built for arm64-v8a and armeabi-v7a; this game installs " +
         plan.abi + ".");
  Archive venture(venture_apk), source(game);
  auto asset = [&](std::string_view name) {
    const auto* entry = venture.find(name);
    if (!entry) fail("The Venture APK lacks " + std::string(name) + ".");
    return entry;
  };
  auto bytes = [&](std::string_view name) { return venture.read(*asset(name), 64 << 20); };
  auto file = [&](std::string_view name) {
    const auto* entry = asset(name);
    fs::create_directories(work);
    auto path = work / fs::path(std::string(name)).filename();
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    venture.extract(*entry, [&](std::span<const std::uint8_t> chunk) {
      out.write(reinterpret_cast<const char*>(chunk.data()), std::streamsize(chunk.size()));
    });
    if (!out) fail("Cannot write " + path.string() + ".");
    return path;
  };
  const std::string assets(kGameAssets), lib = "lib/" + plan.abi + "/", ours = assets + "lib/" + plan.abi + "/";
  const auto loader = std::string(native_host::kPlatformLoader);
  // The 64-bit platform alias and Quest layer live outside the per-ABI game assets.
  const bool a64 = plan.abi == kArm64;
  const std::string alias_asset = a64 ? assets + "platform_alias.so" : ours + "platform_alias.so",
                    quest_layer = a64 ? "assets/quest_layer/libventure_quest_layer.so" : ours + "libventure_quest_layer.so";

  ApkEdit edit;
  edit.player = !player.empty();
  edit.unity_streaming_assets = edit.player && source.find(lib + "libunity.so");
  if (edit.player && (!a64 || plan.execution != native_host::Execution::native))
    fail("This game has no compatible ARM64 libraries.");
  if (plan.horizon_audio_fallback && a64) {
    const std::string audio(native_host::kHorizonAudio);
    if (!source.find(lib + audio)) edit.files[lib + audio] = file(ours + audio);
  }
  std::vector<std::uint8_t> alias;
  auto add_alias = [&](const std::string& name) {
    if (alias.empty()) alias = bytes(alias_asset);
    edit.bytes[lib + name] = named_alias(alias, name);
  };
  for (const auto& r : plan.replace) switch (r.with) {
      case native_host::Supply::vrintegration:
        edit.files[lib + r.library] = file(ours + "libvrintegrationloader.so");
        break;
      case native_host::Supply::vrapi:
        edit.files[lib + r.library] = file(ours + "libvrapi.so");
        if (!a64) edit.files[lib + "libventure_legacy_abi.so"] = file(ours + "libventure_legacy_abi.so");
        break;
      case native_host::Supply::openxr_loader: edit.files[lib + r.library] = file(ours + "libopenxr_loader.so"); break;
      // Meta's loader becomes Venture's; any other platform library becomes an
      // alias of it, so the game has one Platform instance.
      case native_host::Supply::platform:
        if (r.library == loader) edit.files[lib + loader] = file(ours + loader);
        else add_alias(r.library);
        break;
      case native_host::Supply::platform_alias: add_alias(r.library); break;
    }
  if (plan.platform_broker && !edit.files.contains(lib + loader)) edit.files[lib + loader] = file(ours + loader);
  // Leave native headset loaders and Platform-only adaptations alone.
  if (plan.supplies_xr_loader()) edit.files[lib + "libventure_gles.so"] = file(ours + "libventure_gles.so");
  if (plan.quest_layer) {
    edit.files[lib + "libventure_quest_layer.so"] = file(quest_layer);
    auto manifest = bytes("assets/quest_layer/venture_quest_layer.json");
    const auto planned = [&](std::string_view name) {
      return std::ranges::find(plan.layer_extensions, name) != plan.layer_extensions.end();
    };
    if (plan.pico_scene || planned(pico_surface::extension) ||
        std::ranges::any_of(pico_hands::extensions, [&](auto e) { return planned(e.name); })) {
      auto json = parse_json(std::string_view(reinterpret_cast<const char*>(manifest.data()), manifest.size()));
      auto& list = json.at("api_layer").at("instance_extensions");
      const auto append = [&](const auto& extensions) {
        for (const auto& extension : extensions)
          if (planned(extension.name))
            list.push_back({{"name", extension.name}, {"extension_version", std::to_string(extension.version)}});
      };
      append(pico_scene::extensions);
      append(pico_hands::extensions);
      if (planned(pico_surface::extension))
        list.push_back({{"name", pico_surface::extension}, {"extension_version", std::to_string(pico_surface::version)}});
      const auto encoded = json.dump();
      manifest.assign(encoded.begin(), encoded.end());
    }
    edit.bytes["assets/openxr/1/api_layers/implicit.d/venture_quest_layer.json"] = std::move(manifest);
  }
  // The implicit layers installed apps offer: each manifest as its provider
  // ships it, and the library it names from the provider's slice for this ABI.
  // Nothing replaces what the game or another layer already has.
  for (const auto& provider : plan.layer_providers) {
    std::optional<Archive> offered;
    try {
      offered.emplace(provider.apk);
    } catch (const std::exception& e) {
      log::warn("headset", "Skipped the OpenXR layers of {}: {}", provider.package, e.what());
      continue;
    }
    for (const auto& entry : offered->entries()) {
      // The folder's own manifests, as the loader lists them (not its subfolders').
      const auto& name = entry.name;
      if (!name.starts_with(native_host::kImplicitLayers) || !name.ends_with(".json") ||
          name.find('/', native_host::kImplicitLayers.size()) != std::string::npos)
        continue;
      try {
        auto manifest = offered->read(entry, 1 << 20);
        const auto json = parse_json(std::string_view(reinterpret_cast<const char*>(manifest.data()), manifest.size()));
        const auto library = str(field(json, "api_layer"), "library_path");
        // A bare file name, which the loader opens from the game's own libraries.
        if (library.empty() || library.find('/') != std::string::npos) continue;
        const auto* so = offered->find(lib + library);
        if (!so || source.find(lib + library) || source.find(name) || edit.files.contains(lib + library) ||
            edit.bytes.contains(lib + library) || edit.bytes.contains(name))
          continue;
        edit.bytes[lib + library] = offered->read(*so, 64 << 20);
        edit.bytes[name] = std::move(manifest);
      } catch (const std::exception& e) {
        log::warn("headset", "Skipped the OpenXR layer {} of {}: {}", name, provider.package, e.what());
      }
    }
  }

  // Unity's built-in Gear VR provider looks up the package supplying its
  // runtime before calling vrapi_Initialize. Point only the complete C string
  // in this ABI's Unity player at the installed provider. Leave unrelated
  // Android component names, embedded text and all offsets alone.
  if (!edit.player && plan.supplies_vrapi()) {
    if (const auto* entry = source.find(lib + "libunity.so")) {
      constexpr std::string_view old = "com.oculus.systemactivities";
      constexpr auto provider = native_host::kVenturePackage;
      static_assert(provider.size() <= old.size());
      auto data = source.read(*entry, 512ull << 20);
      const std::string_view bytes(reinterpret_cast<const char*>(data.data()), data.size());
      bool changed = false;
      for (auto at = bytes.find(old); at != bytes.npos; at = bytes.find(old, at + old.size())) {
        if ((at && bytes[at - 1]) || at + old.size() >= bytes.size() || bytes[at + old.size()]) continue;
        std::copy(provider.begin(), provider.end(), data.data() + at);
        std::fill(data.data() + at + provider.size(), data.data() + at + old.size(), std::uint8_t{});
        changed = true;
      }
      if (changed) edit.bytes[entry->name] = std::move(data);
    }
  }

  // Java: Venture's classes for the Platform broker, and each Meta OS class
  // the game does not define itself.
  std::vector<std::string> names;
  std::set<std::string> defined;
  for (const auto& entry : source.entries()) {
    if (!edit.player) names.push_back(entry.name);
    if (dex::is_entry(entry.name))
      for (auto& c : dex::classes(source.read(entry, kDexLimit))) defined.insert(std::move(c));
  }
  auto add_dex = [&](std::vector<std::uint8_t> data) {
    const auto name = next_dex_name(names);
    names.push_back(name);
    edit.bytes[name] = std::move(data);
  };
  if (edit.player) add_dex(bytes("assets/player/classes.dex"));
  if (plan.platform_broker || plan.supplies_xr_loader()) add_dex(bytes(assets + "classes.dex"));
  if (plan.meta_java)
    for (const auto& entry : venture.entries()) {
      if (!entry.name.starts_with(assets + "meta/") || !entry.name.ends_with(".dex")) continue;
      auto data = venture.read(entry, kDexLimit);
      const auto classes = dex::classes(data);
      if (std::ranges::none_of(classes, [&](const std::string& c) { return defined.contains(c); }))
        add_dex(std::move(data));
    }

  const auto* manifest = source.find("AndroidManifest.xml");
  if (!manifest) fail("The game's APK has no manifest.");
  if (edit.player) {
    constexpr std::string_view hex = "0123456789abcdef";
    if (sha256.size() != 64 || sha256.find_first_not_of(hex) != sha256.npos)
      fail("The game APK has no valid SHA-256.");
    auto& pin = edit.bytes["assets/venture-play.sha256"];
    for (std::size_t i = 0; i < sha256.size(); i += 2)
      pin.push_back(std::uint8_t(hex.find(sha256[i]) * 16 + hex.find(sha256[i + 1])));
    // Android attaches the game's Application before it starts providers.
    // Resource IDs and PackageManager metadata must already work at attachment.
    const auto xml = source.read(*manifest);
    auto title = parse_manifest(xml);
    auto resources = player_resources(source, player);
    const bool has_resources = !resources.empty();
    if (has_resources && title.label.empty() && title.label_id) {
      try {
        title.label = resource_string(resources, title.label_id);
      } catch (const std::exception&) {
        // The player label falls back to the title's package.
      }
    }
    if (has_resources) edit.bytes["resources.arsc"] = std::move(resources);
    edit.bytes["AndroidManifest.xml"] = native_host::player_manifest(
        bytes("assets/player/AndroidManifest.xml"), xml, plan, player, title, has_resources);
  } else {
    edit.bytes["AndroidManifest.xml"] = native_host::adapt_manifest(source.read(*manifest), plan);
  }
  return edit;
}

ApkEdit adapt_game(const fs::path& game, const native_host::Plan& plan, const fs::path& venture_apk,
                   const fs::path& work) {
  return assemble(game, plan, venture_apk, work, {}, {});
}

ApkEdit prepare_player(const fs::path& game, const native_host::Plan& plan, const fs::path& venture_apk,
                       const fs::path& work, const std::string& package, std::string_view sha256) {
  if (package.empty()) fail("Missing Venture Play package.");
  return assemble(game, plan, venture_apk, work, package, sha256);
}
}  // namespace venture::android
