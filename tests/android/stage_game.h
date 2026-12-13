// SPDX-License-Identifier: GPL-3.0-or-later
// Compiled only into the tracking-independent Android test build.
#pragma once
#include "restrict_manifest.h"
#include "common/android/archive.h"
#include "common/digest.h"
#include "common/paths.h"
#include "common/log.h"
#include <chrono>
#include <fstream>
#include <stop_token>
#include <thread>
#include "common/platform/android/jni.h"
#include <zlib.h>
#include <cstring>
#include <stdexcept>

namespace venture::headset_test {
namespace jni = venture::android;

// A few store IDs trigger Horizon's driver-side Vulkan shader layer even
// with every VR permission and manifest marker absent. Use a distinct
// Android application ID for a disposable diagnostic installation in that
// case. This is the actual package signed by Venture and checked by Binder.
// The signed-in catalog item, ownership check and version stay unchanged.
inline std::string isolate_application(android::ApkEdit& edit, const std::string& original) {
  namespace xml = android::axml;
  auto& manifest = edit.bytes.at("AndroidManifest.xml");
  auto doc = xml::parse(manifest);
  const auto* declared = doc.root.attribute(0, "package");
  if (!declared || xml::text(*declared) != original) throw std::runtime_error("Unexpected source package");
  const auto test_id = original + ".venturetest";
  doc.root.set(0, "package", test_id);
  auto normalize = [&](auto&& self, xml::Node& node) -> void {
    // Retain the original Java class names if the manifest abbreviates them.
    if (node.name == "application" || node.name == "activity" || node.name == "service" ||
        node.name == "provider" || node.name == "receiver" || node.name == "activity-alias") {
      if (const auto* name = node.attribute(0x01010003, "name")) {
        auto value = xml::text(*name);
        if (value.starts_with(".")) node.set(0x01010003, "name", original + value);
        else if (!value.empty() && value.find('.') == value.npos)
          node.set(0x01010003, "name", original + "." + value);
      }
      if (const auto* auth = node.attribute(0x01010018, "authorities")) {
        auto value = xml::text(*auth);
        if (value.starts_with(original + ".")) node.set(0x01010018, "authorities", test_id + value.substr(original.size()));
      }
    }
    for (auto& child : node.children) self(self, child);
  };
  normalize(normalize, doc.root);
  manifest = xml::serialize(doc);
  return test_id;
}

inline void restrict_game(const fs::path& apk, android::ApkEdit& edit, bool online) {
  restrict_manifest(edit, true, true, online);
  android::Archive archive(apk);
  // Same OS addresses as offline_source in headset_sweep.py. Keep string
  // widths and all game logic intact. Only the test copy is changed.
  for (auto& entry : archive.entries()) {
    const bool dex = entry.name.starts_with("classes") && entry.name.ends_with(".dex");
    const bool native = entry.name.starts_with("lib/") && entry.name.ends_with(".so");
    if (!dex && !native && !entry.name.ends_with("global-metadata.dat")) continue;
    // The normal adapter may have redirected Unity's local runtime
    // package already. Apply the same isolation to that edited library.
    const bool unity = entry.name.ends_with("/libunity.so") && edit.bytes.contains(entry.name);
    if (!unity && !android::kept_from_game(entry.name, edit)) continue;
    auto data = unity ? std::move(edit.bytes.at(entry.name)) : archive.read(entry, 512ull << 20);
    std::string_view bytes(reinterpret_cast<const char*>(data.data()), data.size());
    bool changed = unity;
    // Gear VR's optional system profile helper is a Java class lookup in
    // older Unity titles. Keep it when the application ships its own class.
    constexpr std::string_view helper = "com.oculus.svclib.OVR";
    if (entry.name.ends_with("global-metadata.dat") && bytes.find(helper) != bytes.npos) {
      const bool bundled = std::ranges::any_of(archive.entries(), [&](const auto& item) {
        if (!item.name.starts_with("classes") || !item.name.ends_with(".dex")) return false;
        const auto classes = archive.read(item, 512ull << 20);
        return std::string_view(reinterpret_cast<const char*>(classes.data()), classes.size())
                   .find("Lcom/oculus/svclib/OVR;") != std::string_view::npos;
      });
      if (!bundled) {
        for (auto at = bytes.find(helper); at != bytes.npos; at = bytes.find(helper, at + helper.size()))
          std::memcpy(data.data() + at, "vrx", 3);
        changed = true;
      }
    }
    for (std::string_view address : {"com.oculus.ovrmonitormetricsservice", "com.oculus.vrshell",
                                     "com.oculus.systemdriver", "com.oculus.store", "com.meta.photo3d",
                                     "com.oculus.systemactivities", "com.oculus.system_activity",
                                     "com.oculus.avatareditor", "com.oculus.avatar", "com.oculus.home",
                                     "com.oculus.horizon", "com.oculus.scimitar", "com.oculus.assistant",
                                     "com.oculus.navigator", "com.oculus.panelapp", "com.oculus.systemintelligence",
                                     "com.facebook.assistant", "com.facebook.wearable"}) {
      for (auto at = bytes.find(address); at != bytes.npos; at = bytes.find(address, at + address.size())) {
        // ART requires sorted DEX string IDs. Preserve their package prefix.
        if (dex) data[at + address.size() - 1] = 'x';
        else std::memcpy(data.data() + at, "vrx", 3);
        changed = true;
      }
    }
    // Quest exposes the optional Horizon OS SDK to some games even without
    // a uses-native-library element. Model its absence on other headsets.
    if (native) {
      for (std::string_view library : {"libossdk.oculus.so", "libossdk.so", "libhzos.meta.so", "libOVRMrcLib.oculus.so",
                                       "libripcclient.oculus.so"}) {
        for (auto at = bytes.find(library); at != bytes.npos; at = bytes.find(library, at + library.size())) {
          std::memcpy(data.data() + at, "vrx", 3);
          changed = true;
        }
      }
    }
    if (!changed) continue;
    if (dex) {
      if (!bytes.starts_with("dex\n") || data.size() < 112) throw std::runtime_error("Unexpected dex format");
      auto* env = jni::env();
      jni::LocalFrame frame(env);
      auto cls = env->FindClass("java/security/MessageDigest");
      auto factory = env->GetStaticMethodID(cls, "getInstance", "(Ljava/lang/String;)Ljava/security/MessageDigest;");
      auto sha = env->CallStaticObjectMethod(cls, factory, env->NewStringUTF("SHA-1"));
      if (!sha || env->ExceptionCheck()) {
        env->ExceptionClear();
        throw std::runtime_error("Digest unavailable");
      }
      auto id = env->GetMethodID(cls, "digest", "([B)[B");
      auto hash = static_cast<jbyteArray>(env->CallObjectMethod(sha, id, jni::java_bytes(env, std::span(data).subspan(32))));
      if (!jni::take_exception(env).empty() || !hash || env->GetArrayLength(hash) != 20)
        throw std::runtime_error("Dex digest failed");
      env->GetByteArrayRegion(hash, 0, 20, reinterpret_cast<jbyte*>(data.data() + 12));
      const std::uint32_t checksum = adler32(1, data.data() + 12, data.size() - 12);
      std::memcpy(data.data() + 8, &checksum, 4);
    }
    edit.bytes[entry.name] = std::move(data);
  }
}

// Only for startup diagnosis. Check large resources where they were
// installed, without sending game contents or file digests to the host.
inline void verify_contents(const fs::path& source, const fs::path& signed_game,
                            const android::ApkEdit& edit, std::stop_token stop) {
  android::Archive original(source), adapted(signed_game);
  const auto hash = [stop](const android::Archive& zip, const android::Archive::Entry& entry) {
    digest::Sha256 sum;
    zip.extract(entry, [&](auto chunk) { sum.update(chunk); }, stop);
    return sum.finish();
  };
  unsigned resources = 0, adjusted = 0;
  bool original_scripts = true, original_metadata = true;
  for (const auto& file : original.entries()) {
    const auto& name = file.name;
    const bool scripts = name.ends_with("/libil2cpp.so"), metadata = name.ends_with("/global-metadata.dat");
    if (name.ends_with("/") || !(scripts || name.starts_with("assets/") || name.starts_with("res/") ||
                                 name == "resources.arsc")) continue;
    const auto* copy = adapted.find(name);
    if (!copy) throw std::runtime_error("Missing packaged game content");
    const bool changed = !android::kept_from_game(name, edit);
    if (changed) {
      ++adjusted;
      if (scripts) original_scripts = false;
      if (metadata) original_metadata = false;
    } else if (file.size != copy->size || hash(original, file) != hash(adapted, *copy))
      throw std::runtime_error("Unintended change in a packaged game asset");
    else ++resources;
  }
  log::info("headset", "Game content verified={} adjusted={} scripts_original={} metadata_original={}",
            resources, adjusted, original_scripts, original_metadata);
}

inline fs::path stage(const fs::path& apk, const fs::path& plan, const fs::path& config, const meta::Plan& catalog,
                      bool through_play) {
  auto* env = jni::env();
  jni::LocalFrame frame(env);
  auto ctx = jni::context();
  auto dir = env->CallObjectMethod(ctx, env->GetMethodID(env->GetObjectClass(ctx), "getObbDir", "()Ljava/io/File;"));
  if (!jni::take_exception(env).empty() || !dir) throw std::runtime_error("No app expansion directory");
  auto path = static_cast<jstring>(env->CallObjectMethod(dir, env->GetMethodID(env->GetObjectClass(dir),
                                                                          "getAbsolutePath", "()Ljava/lang/String;")));
  if (!jni::take_exception(env).empty() || !path) throw std::runtime_error("No app expansion path");
  auto root = fs::path(jni::utf8(env, path)) / "venture-test";
  if (!fs::create_directory(root)) throw std::runtime_error("A staged game already exists");
  try {
    fs::copy_file(plan, root / "plan.json");
    fs::copy_file(apk, root / "game.apk");
    // Through Play the launcher copies expansions directly from its private
    // store after installation. Avoid a redundant second copy of every OBB.
    if (through_play) return root;
    fs::copy_file(config, root / "venture-settings.json");
    fs::create_directory(root / "assets");
    for (const auto& file : catalog.files) {
      if (file.kind != "asset" && file.kind != "obb") continue;
      const auto name = fs::path(file.name);
      if (name.empty() || name != name.filename() || name == "." || name == "..")
        throw std::runtime_error("Invalid expansion file");
      const auto source = plan.parent_path() / name;
      if (fs::is_regular_file(fs::symlink_status(source))) fs::copy_file(source, root / "assets" / name);
    }
  } catch (...) {
    std::error_code ec;
    fs::remove_all(root, ec);
    throw;
  }
  return root;
}

// For a full Play test, wait for the host to screen the exact APK that
// Venture signed. Install only the private original, never external data.
inline void wait_for_screen(const fs::path& staged, const fs::path& signed_apk, std::stop_token stop) {
  std::ifstream input(signed_apk, std::ios::binary);
  const auto hash = digest::sha256(input);
  // The host's shell and this app have different external storage
  // permissions. A directory entry is atomic and requires no shared file
  // read. Only the digest of the private signed file can release the wait.
  const auto receipt = staged / ("screened-" + hash);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(3);
  while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline) {
    if (!fs::is_directory(staged)) break;
    if (fs::is_directory(fs::symlink_status(receipt))) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  throw std::runtime_error("No matching screen result for the signed game");
}

// The sweep normally creates the test markers after an ADB install. For
// this path, use the same storage access Venture uses to copy game assets.
inline void record_install(const fs::path& staged, const std::string& package, const Json& profile,
                           const meta::Plan& plan, auto copy) {
  if (!paths::safe_package(package)) throw std::runtime_error("Invalid recording package");
  const auto target = staged.parent_path().parent_path() / package;
  if (package != plan.package) {
    // Match Android's expansion filename convention for this installation.
    // Leave the original store files and plan untouched.
    if (package != plan.package + ".venturetest") throw std::runtime_error("Invalid test installation");
    const auto suffix = "." + plan.package + ".obb";
    for (const auto& file : plan.files) {
      if (file.kind != "obb" || !file.name.ends_with(suffix)) continue;
      const auto prefix = file.name.substr(0, file.name.size() - suffix.size());
      if (!prefix.starts_with("main.") && !prefix.starts_with("patch.")) continue;
      const auto version = prefix.substr(prefix.find('.') + 1);
      if (version.empty() || version.find_first_not_of("0123456789") != std::string::npos) continue;
      const auto source = target / file.name;
      const auto dest = target / (prefix + "." + package + ".obb");
      if (fs::is_regular_file(fs::symlink_status(source)) && !fs::exists(dest)) fs::rename(source, dest);
    }
  }
  // Stage just the public markers and synthetic input in private cache.
  // Exercise the same storage path as expansions on a first-time grant.
  const auto folder = jni::app().cache / "play" / package / "recording";
  fs::create_directories(folder);
  std::vector<fs::path> markers;
  const auto write = [&](const fs::path& path, const std::string& data) {
    paths::atomic_write(path, data);
    markers.push_back(path);
  };
  write(folder / "record", "");
  write(folder / "identity", "");
  if (field(profile, "pluginState") == true) write(folder / "plugin-state", "");
  if (field(profile, "immediateFocus") == true) write(folder / "immediate-focus", "");
  if (field(profile, "focusAfterFrame") == true) write(folder / "focus-after-frame", "");
  if (field(profile, "startupFrames") == true) write(folder / "startup-frames", "");
  if (field(profile, "sequentialImages") == true) write(folder / "sequential-images", "");
  if (str(profile, "headset") == "pico") write(folder / "pico", "");
  if (field(profile, "extensions").contains("XR_EXT_hand_tracking")) write(folder / "tracked-hands", "");
  const auto& input = field(profile, "playInput");
  if (input.is_object()) write(folder / "input.json", input.dump());
  const auto& sample = field(profile, "unpaced");
  if (sample.is_array() && sample.size() == 2 && sample[0].is_number_unsigned() && sample[1].is_number_unsigned()) {
    const auto start = sample[0].get<unsigned>(), end = sample[1].get<unsigned>();
    if (start && end <= 1800 && end > start && end - start <= 30)
      write(folder / ("unpaced-" + std::to_string(start) + "-" + std::to_string(end)), "");
  }
  const auto size = str(profile, "viewSize");
  for (const auto* allowed : {"1024", "1280", "1440", "1536", "1680", "1792", "1920", "2048"})
    if (size == allowed) write(folder / ("size-" + size), "");
  const auto refresh = str(profile, "refresh");
  for (const auto* allowed : {"60", "72", "80", "90", "120"})
    if (refresh == allowed) write(folder / ("refresh-" + refresh), "");
  copy(package, markers, "venture-test");
  for (const auto& marker : markers) {
    std::error_code ec;
    fs::remove(marker, ec);
  }
}
}  // namespace venture::headset_test
