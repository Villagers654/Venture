// Native hosts: what a Quest APK declares for a headset's own Android, and the
// plan that keeps the headset's native pieces and supplies only what is
// Meta-specific and missing (docs/design/native-headsets.md).
#include "common/android/apk_rewrite.h"
#include "common/android/archive.h"
#include "common/android/axml.h"
#include "common/android/dex.h"
#include "common/android/elf.h"
#include "android_game/gles/no_error.h"
#include "common/android/game_adapter.h"
#include "common/android/headset_games.h"
#include "common/digest.h"
#include "common/meta/store.h"
#include "common/android/manifest.h"
#include "common/android/native_host.h"
#include "common/json.h"
#include "common/quest_xr_surface.h"
#include "launcher/headset_check.h"

#include <doctest/doctest.h>
#include <miniz.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <stop_token>
#include <tuple>

using namespace venture;
namespace nh = venture::android::native_host;

namespace {
// A compiled AndroidManifest.xml from an element tree. Attributes with a
// resource ID go through the XML resource map; with `named` false their
// names are empty, as in shrunk APKs.
struct Attr {
  std::string name;
  std::uint32_t id = 0;
  enum Kind { text, integer, boolean, reference } kind = text;
  std::string value;
  std::uint32_t number = 0;
};
struct Node {
  std::string tag;
  std::vector<Attr> attrs;
  std::vector<Node> children;
};
Attr text(std::string name, std::uint32_t id, std::string value) { return {std::move(name), id, Attr::text, std::move(value)}; }
Attr integer(std::string name, std::uint32_t id, std::uint32_t value) { return {std::move(name), id, Attr::integer, {}, value}; }
constexpr std::uint32_t kName = 0x01010003, kMinSdk = 0x0101020c, kTargetSdk = 0x01010270;

std::vector<std::uint8_t> compile(const Node& root, bool named = true) {
  std::vector<std::string> strings;
  std::vector<std::uint32_t> ids;
  std::map<std::pair<std::string, std::uint32_t>, std::uint32_t> attr_names;
  std::map<std::string, std::uint32_t> plain;
  // Attribute names with resource IDs come first: the map indexes the pool.
  std::function<void(const Node&)> collect_ids = [&](const Node& node) {
    for (const auto& a : node.attrs)
      if (a.id && !attr_names.contains({a.name, a.id})) {
        attr_names[{a.name, a.id}] = std::uint32_t(strings.size());
        strings.push_back(named ? a.name : "");
        ids.push_back(a.id);
      }
    for (const auto& child : node.children) collect_ids(child);
  };
  collect_ids(root);
  auto intern = [&](const std::string& s) {
    auto [it, added] = plain.try_emplace(s, std::uint32_t(strings.size()));
    if (added) strings.push_back(s);
    return it->second;
  };
  std::vector<std::uint8_t> out;
  auto u16 = [](std::vector<std::uint8_t>& v, std::uint32_t x) {
    v.push_back(std::uint8_t(x));
    v.push_back(std::uint8_t(x >> 8));
  };
  auto u32 = [&](std::vector<std::uint8_t>& v, std::uint32_t x) {
    u16(v, x & 0xffff);
    u16(v, x >> 16);
  };
  std::vector<std::uint8_t> body;
  std::function<void(const Node&)> emit = [&](const Node& node) {
    const auto tag = intern(node.tag);
    std::vector<std::uint8_t> e;
    u16(e, 0x102);
    u16(e, 16);
    u32(e, 16 + 20 + std::uint32_t(node.attrs.size()) * 20);
    u32(e, 1);
    u32(e, 0xffffffff);
    u32(e, 0xffffffff);
    u32(e, tag);
    u16(e, 20);
    u16(e, 20);
    u16(e, std::uint32_t(node.attrs.size()));
    u16(e, 0);
    u16(e, 0);
    u16(e, 0);
    for (const auto& a : node.attrs) {
      const auto name = a.id ? attr_names.at({a.name, a.id}) : intern(a.name);
      std::uint32_t raw = 0xffffffff, data = a.number;
      std::uint8_t type = a.kind == Attr::integer ? 0x10 : 0x12;
      if (a.kind == Attr::text) {
        raw = data = intern(a.value);
        type = 0x03;
      }
      if (a.kind == Attr::boolean) data = a.number ? 0xffffffffu : 0u;
      if (a.kind == Attr::reference) type = android::axml::kReference;
      u32(e, 0xffffffff);
      u32(e, name);
      u32(e, raw);
      u16(e, 8);
      e.push_back(0);
      e.push_back(type);
      u32(e, data);
    }
    body.insert(body.end(), e.begin(), e.end());
    for (const auto& child : node.children) emit(child);
    std::vector<std::uint8_t> end;
    u16(end, 0x103);
    u16(end, 16);
    u32(end, 24);
    u32(end, 1);
    u32(end, 0xffffffff);
    u32(end, 0xffffffff);
    u32(end, tag);
    body.insert(body.end(), end.begin(), end.end());
  };
  emit(root);
  // String pool, UTF-16.
  std::vector<std::uint8_t> data;
  std::vector<std::uint32_t> offsets;
  for (const auto& s : strings) {
    offsets.push_back(std::uint32_t(data.size()));
    u16(data, std::uint32_t(s.size()));
    for (char c : s) u16(data, std::uint8_t(c));
    u16(data, 0);
  }
  while (data.size() % 4) data.push_back(0);
  std::vector<std::uint8_t> head;
  const std::uint32_t pool_header = 28, start = pool_header + std::uint32_t(offsets.size()) * 4;
  u16(head, 1);
  u16(head, pool_header);
  u32(head, start + std::uint32_t(data.size()));
  u32(head, std::uint32_t(strings.size()));
  u32(head, 0);
  u32(head, 0);
  u32(head, start);
  u32(head, 0);
  for (auto o : offsets) u32(head, o);
  head.insert(head.end(), data.begin(), data.end());
  u16(head, 0x180);
  u16(head, 8);
  u32(head, 8 + std::uint32_t(ids.size()) * 4);
  for (auto id : ids) u32(head, id);
  head.insert(head.end(), body.begin(), body.end());
  u16(out, 3);
  u16(out, 8);
  u32(out, 8 + std::uint32_t(head.size()));
  out.insert(out.end(), head.begin(), head.end());
  return out;
}

Node filter(std::vector<std::string> actions, std::vector<std::string> categories) {
  Node f{"intent-filter"};
  for (auto& a : actions) f.children.push_back({"action", {text("name", kName, a)}});
  for (auto& c : categories) f.children.push_back({"category", {text("name", kName, c)}});
  return f;
}
constexpr const char* kMain = "android.intent.action.MAIN";
constexpr const char* kLauncher = "android.intent.category.LAUNCHER";
constexpr const char* kQuestVr = "com.oculus.intent.category.VR";
constexpr const char* kImmersive = "org.khronos.openxr.intent.category.IMMERSIVE_HMD";

// A Quest game's manifest: a VR activity, a launcher alias, a service.
Node quest_manifest(std::uint32_t min_sdk = 29) {
  return {"manifest",
          {text("package", 0, "com.example.questgame"), integer("versionCode", 0x0101021b, 7)},
          {{"uses-sdk", {integer("minSdkVersion", kMinSdk, min_sdk), integer("targetSdkVersion", kTargetSdk, 32)}},
           {"application",
            {},
            {{"meta-data", {text("name", kName, "com.oculus.supportedDevices"), text("value", 0, "quest3")}},
             {"uses-native-library", {text("name", kName, "libopenxr.google.so")}},
             {"activity",
              {text("name", kName, "com.unity3d.player.UnityPlayerActivity")},
              {filter({kMain}, {kQuestVr}), filter({"android.intent.action.VIEW"}, {kLauncher})}},
             {"activity-alias", {text("name", kName, ".Launcher")}, {filter({kMain}, {kLauncher})}},
             {"service", {text("name", kName, ".Sync")}, {filter({kMain}, {"x.y.SERVICE"})}}}}}};
}

Node player_template() {
  Node shell = quest_manifest(30);
  shell.attrs[0].value = "org.venture_emu.play.template";
  shell.children[1].children = {
      {"provider", {text("name", kName, "org.venture_emu.play.Stage"), text("process", 0x01010011, ":stage")}},
      {"activity", {text("name", kName, "org.venture_emu.play.Entry"), text("process", 0x01010011, ":game")},
       {filter({kMain}, {kImmersive})}}};
  return shell;
}

std::vector<std::string> quest_entries() {
  return {"AndroidManifest.xml", "classes.dex", "lib/arm64-v8a/libil2cpp.so", "lib/arm64-v8a/libunity.so",
          "lib/arm64-v8a/libOVRPlugin.so", "lib/arm64-v8a/libopenxr_loader.so",
          "lib/arm64-v8a/libovrplatformloader.so", "lib/arm64-v8a/nested/libskip.so", "lib/arm64-v8a/readme.txt",
          "assets/bin/Data/data.unity3d"};
}

// A Meta headset: its own VrApi, platform service and every Quest extension.
nh::HostProfile meta_host() {
  nh::HostProfile host{.abis = {"arm64-v8a", "armeabi-v7a"}, .android_api = 34, .xr_api_minor = 1,
                       .vrapi = true, .platform_service = true, .launch_categories = {kQuestVr}};
  for (const auto& e : quest_xr::kExtensions) host.xr_extensions.emplace(e.name, e.version);
  host.xr_extensions["XR_KHR_opengl_es_enable"] = 10;
  return host;
}
// Another vendor's Android: OpenXR 1.0, a few Quest extensions, an AArch64-only CPU.
nh::HostProfile other_host() {
  return {.abis = {"arm64-v8a"}, .android_api = 33, .xr_api_minor = 0,
          .xr_extensions = {{"XR_KHR_opengl_es_enable", 10}, {"XR_KHR_vulkan_enable2", 2},
                            {"XR_FB_display_refresh_rate", 1}, {"XR_EXT_hand_tracking", 4}},
          .launch_categories = {kLauncher, kImmersive},
          .launch_metadata = {{"example.vr.mode", "immersive"}}};
}
bool has(const std::vector<std::string>& list, std::string_view value) {
  return std::ranges::find(list, value) != list.end();
}
}  // namespace

TEST_CASE("APK manifests give their SDK levels, launch filters and requested system libraries") {
  for (bool named : {true, false}) {
    CAPTURE(named);
    const auto m = android::parse_manifest(compile(quest_manifest(), named));
    CHECK(m.package == "com.example.questgame");
    CHECK(m.version_code == 7);
    CHECK(m.min_sdk == 29);
    CHECK(m.target_sdk == 32);
    REQUIRE(m.launch_filters.size() == 2);  // the VIEW filter and the service are not launch entries
    CHECK_FALSE(m.launch_filters[0].alias);
    CHECK(m.launch_filters[0].categories == std::vector<std::string>{kQuestVr});
    CHECK(m.launch_filters[1].alias);
    CHECK(m.launch_filters[1].categories == std::vector<std::string>{kLauncher});
    CHECK(m.native_libraries == std::vector<std::string>{"libopenxr.google.so"});
  }
  // Written as text, and a preview code name that is no level.
  Node sdk{"manifest", {text("package", 0, "com.example.game")},
           {{"uses-sdk", {text("minSdkVersion", kMinSdk, "26"), text("targetSdkVersion", kTargetSdk, "Baklava")}}}};
  const auto m = android::parse_manifest(compile(sdk));
  CHECK(m.min_sdk == 26);
  CHECK(m.target_sdk == 0);
  CHECK(m.launch_filters.empty());
}

TEST_CASE("an APK profile lists each ABI slice's libraries and the categories real activities launch with") {
  const auto profile = nh::profile(android::parse_manifest(compile(quest_manifest())), quest_entries());
  CHECK(profile.package == "com.example.questgame");
  REQUIRE(profile.slices.size() == 1);
  CHECK(profile.slices.at("arm64-v8a") == std::vector<std::string>{"libOVRPlugin.so", "libil2cpp.so",
                                                                   "libopenxr_loader.so", "libovrplatformloader.so",
                                                                   "libunity.so"});
  CHECK(profile.activity_categories == std::vector<std::string>{kQuestVr});
  CHECK(profile.alias_categories == std::vector<std::string>{kLauncher});
  CHECK(profile.native_libraries == std::vector<std::string>{"libopenxr.google.so"});

  // The same from an APK file.
  const auto apk = fs::temp_directory_path() /
                   ("venture-native-host-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".apk");
  {
    mz_zip_archive z{};
    REQUIRE(mz_zip_writer_init_file(&z, paths::utf8(apk).c_str(), 0));
    const auto xml = compile(quest_manifest());
    REQUIRE(mz_zip_writer_add_mem(&z, "AndroidManifest.xml", xml.data(), xml.size(), MZ_DEFAULT_COMPRESSION));
    for (const auto& name : quest_entries())
      if (name != "AndroidManifest.xml") REQUIRE(mz_zip_writer_add_mem(&z, name.c_str(), "x", 1, MZ_DEFAULT_COMPRESSION));
    REQUIRE(mz_zip_writer_finalize_archive(&z));
    REQUIRE(mz_zip_writer_end(&z));
  }
  const auto from_file = nh::profile(apk);
  std::error_code ec;
  fs::remove(apk, ec);
  CHECK(from_file.slices == profile.slices);
  CHECK(from_file.activity_categories == profile.activity_categories);
}

TEST_CASE("A fresh standalone headset gets documented launch tags without guessing capabilities") {
  nh::HostProfile pico;
  nh::complete_launch_markers(pico, "PICO Interactive", "", "");
  nh::complete_launch_markers(pico, "", "Pico", "PICO 4 Ultra");
  REQUIRE(pico.launch_categories.size() == 2);
  CHECK(has(pico.launch_categories, "com.picovr.intent.category.VR"));
  CHECK(has(pico.launch_categories, kImmersive));
  REQUIRE(pico.launch_metadata.size() == 1);
  CHECK(pico.launch_metadata[0].first == "pvr.app.type");
  CHECK(pico.launch_metadata[0].second == "vr");
  CHECK(pico.xr_extensions.empty());
  CHECK_FALSE(pico.platform_service);

  nh::HostProfile pimax;
  nh::complete_launch_markers(pimax, "", "PIMAX", "Crystal");
  REQUIRE(pimax.launch_metadata.size() == 1);
  CHECK(pimax.launch_metadata[0].first == "com.pimax.vr.application.mode");
  CHECK(pimax.launch_metadata[0].second == "vr");
  pimax.launch_metadata[0].second = "observed";
  nh::complete_launch_markers(pimax, "", "", "Pimax Crystal");
  REQUIRE(pimax.launch_metadata.size() == 1);
  CHECK(pimax.launch_metadata[0].second == "observed");
  CHECK(pimax.launch_categories.empty());

  auto other = meta_host();
  nh::complete_launch_markers(other, "Oculus", "Meta", "Quest 3");
  nh::complete_launch_markers(other, "picoscope", "pimaxsim", "sample-pico");
  CHECK(other.launch_categories == meta_host().launch_categories);
  CHECK(other.launch_metadata.empty());
}

TEST_CASE("Horizon Java clients can start the Platform broker without a legacy native loader") {
  auto doc = quest_manifest();
  doc.children.insert(doc.children.begin(), Node{"uses-horizonos-supplement",
      {text("name", 0, "horizonos-supplement-hzplatformclientcore")}});
  auto xml = compile(doc);
  auto apk = nh::profile(android::parse_manifest(xml), quest_entries());
  REQUIRE(apk.horizon_platform);
  std::erase(apk.slices.at("arm64-v8a"), "libovrplatformloader.so");
  auto plan = nh::plan(apk, other_host());
  REQUIRE(plan.platform_broker);
  REQUIRE(plan.meta_java);
  CHECK_FALSE(android::parse_manifest(nh::adapt_manifest(xml, plan)).horizon_platform);
  auto native = nh::plan(apk, meta_host());
  CHECK_FALSE(native.platform_broker);
  CHECK(android::parse_manifest(nh::adapt_manifest(xml, native)).horizon_platform);
  doc.children.front().attrs = {text("name", 0, "unrelated")};
  CHECK_FALSE(android::parse_manifest(compile(doc)).horizon_platform);
}

TEST_CASE("on a Meta headset a Quest game runs as it is") {
  const auto apk = nh::profile(android::parse_manifest(compile(quest_manifest())), quest_entries());
  const auto plan = nh::plan(apk, meta_host());
  CHECK(plan.execution == nh::Execution::native);
  CHECK(plan.abi == "arm64-v8a");
  CHECK(plan.replace.empty());
  CHECK_FALSE(plan.quest_layer);
  CHECK(plan.layer_extensions.empty());
  CHECK_FALSE(plan.lower_api_version);
  CHECK_FALSE(plan.meta_java);
  CHECK(plan.add_categories.empty());
  CHECK(plan.blockers.empty());
}

TEST_CASE("on another headset Venture supplies only the Meta pieces its Android and runtime lack") {
  const auto apk = nh::profile(android::parse_manifest(compile(quest_manifest())), quest_entries());
  const auto host = other_host();
  const auto plan = nh::plan(apk, host);
  CHECK(plan.blockers.empty());
  CHECK(plan.execution == nh::Execution::native);
  CHECK(plan.abi == "arm64-v8a");
  // The bundled loader gives way to one that finds the device's runtime, and the
  // platform loader to Venture's. OVRPlugin, the engine and the game stay native.
  REQUIRE(plan.replace.size() == 2);
  CHECK(plan.replace[0].library == "libopenxr_loader.so");
  CHECK(plan.replace[0].with == nh::Supply::openxr_loader);
  CHECK(plan.replace[1].library == "libovrplatformloader.so");
  CHECK(plan.replace[1].with == nh::Supply::platform);
  CHECK(plan.meta_java);
  CHECK(plan.quest_layer);
  CHECK(plan.lower_api_version);
  // The layer answers exactly the Quest extensions the runtime lacks.
  CHECK_FALSE(has(plan.layer_extensions, "XR_FB_display_refresh_rate"));
  CHECK(has(plan.layer_extensions, "XR_FB_foveation"));
  CHECK(has(plan.layer_extensions, "XR_META_headset_id"));
  // Composition fallbacks in the PC renderer don't ship in the Android layer.
  CHECK_FALSE(has(plan.layer_extensions, "XR_KHR_composition_layer_cylinder"));
  CHECK_FALSE(has(plan.layer_extensions, "XR_FB_composition_layer_image_layout"));
  CHECK_FALSE(has(plan.layer_extensions, "XR_KHR_loader_init"));  // the device's loader owns it
  for (const auto& name : plan.layer_extensions) {
    const auto* extension = quest_xr::find(name);
    REQUIRE(extension);
    CHECK(extension->kind == quest_xr::Kind::emulated);
    CHECK_FALSE(host.xr_extensions.contains(name));
  }
  // The alias's LAUNCHER does not count; both categories the shell wants are added.
  CHECK(plan.add_categories == std::vector<std::string>{kLauncher, kImmersive});
  CHECK(plan.set_metadata == host.launch_metadata);

  // A VrApi game: Venture's VrApi on the device's OpenXR runtime.
  auto vrapi = apk;
  vrapi.slices["arm64-v8a"] = {"libmain.so", "libvrapi.so"};
  const auto vrapi_plan = nh::plan(vrapi, host);
  REQUIRE(vrapi_plan.replace.size() == 1);
  CHECK(vrapi_plan.replace[0].library == "libvrapi.so");
  CHECK(vrapi_plan.replace[0].with == nh::Supply::vrapi);
  CHECK(vrapi_plan.quest_layer);
  vrapi.slices["arm64-v8a"].push_back("libvrintegrationloader.so");
  const auto legacy = nh::plan(vrapi, host);
  REQUIRE(legacy.replace.size() == 2);
  CHECK(legacy.replace[1].with == nh::Supply::vrintegration);
  CHECK(legacy.replace[1].library == "libvrintegrationloader.so");
  auto native = host;
  native.vrapi = true;
  CHECK(nh::plan(vrapi, native).replace.empty());

  // A runtime at OpenXR 1.1 with every Quest extension needs no layer.
  auto full = host;
  full.xr_api_minor = 1;
  for (const auto& e : quest_xr::kExtensions) full.xr_extensions.emplace(e.name, e.version);
  const auto full_plan = nh::plan(apk, full);
  CHECK_FALSE(full_plan.quest_layer);
  CHECK(full_plan.layer_extensions.empty());
  CHECK(full_plan.replace.size() == 2);  // still no Meta runtime or platform service
}

TEST_CASE("an ARM32-only game runs natively where the CPU has AArch32 and translated where it has not") {
  auto apk = nh::profile(android::parse_manifest(compile(quest_manifest())), quest_entries());
  apk.slices = {{"armeabi-v7a", {"libmain.so", "libvrapi.so"}}};
  auto with_a32 = other_host();
  with_a32.abis = {"arm64-v8a", "armeabi-v7a"};
  const auto native = nh::plan(apk, with_a32);
  CHECK(native.execution == nh::Execution::native);
  CHECK(native.abi == "armeabi-v7a");
  CHECK(has(native.layer_extensions, "XR_META_headset_id"));
  CHECK(has(native.layer_extensions, "XR_FB_spatial_entity"));

  const auto translated = nh::plan(apk, other_host());
  CHECK(translated.execution == nh::Execution::translated_a32);
  CHECK(translated.abi == "armeabi-v7a");
  CHECK(translated.blockers.empty());
  // Extensions whose structures the A32 adapters do not translate stay out.
  for (const auto& name : translated.layer_extensions) CHECK(quest_xr::find(name)->isa == quest_xr::Isa::any);
  CHECK_FALSE(has(translated.layer_extensions, "XR_META_headset_id"));
  CHECK(has(translated.layer_extensions, "XR_FB_foveation"));
}

TEST_CASE("the headset check reports the host, its 32-bit support and each game's plan") {
  namespace check = venture::launcher::headset;
  auto host = other_host();
  host.abis = {"arm64-v8a", "armeabi-v7a"};
  check::HostFacts facts{.abis32 = {"armeabi-v7a", "armeabi"}, .device = "Vendor Headset", .runtime = "Runtime 1.2.3",
                         .page_size = 16384, .install_permission = true, .obb_access = true};
  facts.runtimes.push_back({"system", "armeabi-v7a", "com.vendor.xr", "/lib/arm/libxr.so", true});
  const auto text = check::describe_host(host, facts);
  CHECK(text.find("Device: Vendor Headset") != std::string::npos);
  CHECK(text.find("page size 16384") != std::string::npos);
  CHECK(text.find("Venture may place expansion files in Android/obb: yes") != std::string::npos);
  CHECK(text.find("32-bit ABIs (Build.SUPPORTED_32_BIT_ABIS): armeabi-v7a, armeabi") != std::string::npos);
  CHECK(text.find("ARM32 games: run natively") != std::string::npos);
  CHECK(text.find("OpenXR: Runtime 1.2.3, accepts version 1.0") != std::string::npos);
  CHECK(text.find("Runtime broker (system, armeabi-v7a): com.vendor.xr /lib/arm/libxr.so\n") != std::string::npos);
  CHECK(text.find("System runtime manifest") == std::string::npos);
  host.xr_system_libraries = {{"arm64-v8a", "libxr64.so"}, {"armeabi-v7a", "libxr.so"}};
  const auto manifests = check::describe_host(host, facts);
  CHECK(manifests.find("System runtime manifest (arm64-v8a): libxr64.so\n") != std::string::npos);
  CHECK(manifests.find("System runtime manifest (armeabi-v7a): libxr.so\n") != std::string::npos);
  CHECK(text.find("OpenXR layers offered by installed apps: none\n") != std::string::npos);
  host.layer_providers = {{"org.example.layers", "1.2", 7, "/data/app/org.example.layers/base.apk"}};
  const auto more = check::describe_host(host, facts);
  CHECK(more.find("OpenXR layers offered by installed apps: org.example.layers 1.2\n") != std::string::npos);
  CHECK(more.find("OpenXR layer providers enabled: none\n") != std::string::npos);
  host.approved_layers.insert(host.layer_providers.front().key());
  CHECK(check::describe_host(host, facts).find("OpenXR layer providers enabled: org.example.layers\n") != std::string::npos);
  CHECK(text.find("XR_FB_display_refresh_rate v1") != std::string::npos);
  const auto bare = check::describe_host(other_host(), {});
  CHECK(bare.find("ARM32 games: cannot run here") != std::string::npos);
  CHECK(bare.find("OpenXR: no runtime answered") != std::string::npos);
  CHECK(bare.find("Runtime brokers: none answered") != std::string::npos);
  CHECK(bare.find("Venture may place expansion files in Android/obb: no") != std::string::npos);

  auto apk = nh::profile(android::parse_manifest(compile(quest_manifest())), quest_entries());
  apk.slices = {{"armeabi-v7a", {"libmain.so", "libvrapi.so"}}};
  check::GameFacts game{.name = "Old Game", .package = "com.example.old", .version = "1.0", .apk = apk,
                        .installed_version = 7, .signed_by_venture = true, .adapted_current = false};
  auto described = check::describe_game(game, host);
  CHECK(described.find("--- Old Game (com.example.old) 1.0 ---") != std::string::npos);
  CHECK(described.find("version code 7, signed by Venture: yes, adapted by this Venture: no") != std::string::npos);
  CHECK(described.find("Runs: natively, armeabi-v7a") != std::string::npos);
  CHECK(described.find("Replaced: libvrapi.so with Venture's VrApi") != std::string::npos);
  described = check::describe_game(game, other_host());
  CHECK(described.find("needs a CPU with a 32-bit mode") != std::string::npos);

  check::GameFacts unreadable{.package = "com.example.gone", .apk_error = "no such file"};
  described = check::describe_game(unreadable, host);
  CHECK(described.find("--- com.example.gone") != std::string::npos);
  CHECK(described.find("On the headset: not installed") != std::string::npos);
  CHECK(described.find("APK: could not be read (no such file)") != std::string::npos);
}

TEST_CASE("headset installs keep an existing unverified package and its saves intact") {
  namespace check = venture::launcher::headset;
  // A fresh install has no certificate. Version 0 is already installed.
  CHECK(check::install_conflict(-1, false).empty());
  CHECK(check::install_conflict(0, true).empty());
  CHECK(check::install_conflict(205018173, true).empty());
  const auto reason = check::install_conflict(0, false);
  REQUIRE_FALSE(reason.empty());
  CHECK(check::install_conflict(205018173, false) == reason);
  CHECK(reason.find("saves") != std::string_view::npos);

  check::GameFacts game{.package = "example.game", .installed_version = 0};
  auto description = check::describe_game(game, other_host());
  CHECK(description.find("Blocked before installation") != std::string::npos);
  CHECK(description.find(reason) != std::string::npos);
  game.signed_by_venture = true;
  CHECK(check::describe_game(game, other_host()).find(reason) == std::string::npos);
  game.installed_version = -1;
  game.signed_by_venture = false;
  CHECK(check::describe_game(game, other_host()).find(reason) == std::string::npos);
}

TEST_CASE("the Linux headset check reports the sandbox and the runtime's own lines") {
  namespace check = venture::launcher::headset;
  const auto text = check::describe_linux({.sandbox = "Flatpak org.venture_emu.Venture (stable)",
                                           .session = "Wayland (wayland-0)",
                                           .runtime = "CPU: AArch64, page size 4096\nCPU engine for A64 games: native-a64 (x)"});
  CHECK(text.find("Sandbox: Flatpak org.venture_emu.Venture (stable)\n") != std::string::npos);
  CHECK(text.find("Launcher display: Wayland (wayland-0)\n") != std::string::npos);
  CHECK(text.find("CPU engine for A64 games: native-a64 (x)\n") != std::string::npos);
  CHECK(text.find("--host-check") == std::string::npos);
  const auto failed = check::describe_linux({.runtime_error = "exited with code 1"});
  CHECK(failed.find("Sandbox: none\n") != std::string::npos);
  CHECK(failed.find("venture-runtime --host-check: exited with code 1\n") != std::string::npos);
  CHECK(check::describe_linux({}).find("printed nothing") != std::string::npos);
}

TEST_CASE("a native host plan names what stops a game") {
  auto apk = nh::profile(android::parse_manifest(compile(quest_manifest(36))), quest_entries());
  auto host = other_host();
  auto plan = nh::plan(apk, host);
  REQUIRE(plan.blockers.size() == 1);
  CHECK(plan.blockers[0].find("Android API 36") != std::string::npos);

  apk.min_sdk = 29;
  apk.slices = {{"x86_64", {"libmain.so"}}};
  plan = nh::plan(apk, host);
  CHECK(plan.execution == nh::Execution::unsupported);
  REQUIRE(plan.blockers.size() == 1);
  CHECK(plan.blockers[0].find("x86_64") != std::string::npos);

  apk.slices = {{"arm64-v8a", {"libopenxr_loader.so"}}};
  host.xr_extensions = {{"XR_EXT_hand_tracking", 4}};
  plan = nh::plan(apk, host);
  REQUIRE(plan.blockers.size() == 1);
  CHECK(plan.blockers[0].find("OpenGL ES") != std::string::npos);

  // A game without native code runs on any of them.
  apk.slices.clear();
  plan = nh::plan(apk, other_host());
  CHECK(plan.execution == nh::Execution::native);
  CHECK(plan.abi.empty());
  CHECK_FALSE(plan.quest_layer);
}

TEST_CASE("the Quest extension surface names each extension once") {
  std::set<std::string_view> names;
  for (const auto& extension : quest_xr::kExtensions) {
    CHECK(names.insert(extension.name).second);
    CHECK(extension.version > 0);
    CHECK(quest_xr::find(extension.name) == &extension);
  }
  CHECK(quest_xr::find("XR_NOT_an_extension") == nullptr);
}

namespace {
const android::axml::Node* child(const android::axml::Node& node, std::string_view tag, std::string_view name = {}) {
  for (const auto& c : node.children) {
    if (c.text || c.name != tag) continue;
    const auto* a = c.attribute(0x01010003, "name");
    if (name.empty() || (a && android::axml::text(*a) == name)) return &c;
  }
  return nullptr;
}
}  // namespace

TEST_CASE("standalone adaptation raises legacy targets to the Android install floor only when necessary") {
  for (const auto& [api, original, target] : {std::tuple{33, 22, 22}, {34, 22, 23}, {34, 23, 23},
                                            {35, 22, 24}, {35, 23, 24}, {35, 32, 32}, {0, 22, 22}}) {
    CAPTURE(api);
    CAPTURE(original);
    CAPTURE(target);
    auto manifest = quest_manifest(19);
    manifest.children[0].attrs[1] = integer("targetSdkVersion", kTargetSdk, original);
    const auto xml = compile(manifest, false);
    auto host = meta_host();
    host.android_api = api;
    const auto plan = nh::plan(nh::profile(android::parse_manifest(xml), quest_entries()), host);
    const auto result = android::parse_manifest(nh::adapt_manifest(xml, plan));
    CHECK(result.target_sdk == target);
    CHECK(result.min_sdk == 19);
    CHECK(android::parse_manifest(xml).target_sdk == original);
  }
}

TEST_CASE("binary manifests survive a parse and rewrite with every field intact") {
  for (bool named : {true, false}) {
    CAPTURE(named);
    const auto original = compile(quest_manifest(), named);
    const auto rewritten = android::axml::serialize(android::axml::parse(original));
    const auto a = android::parse_manifest(original), b = android::parse_manifest(rewritten);
    CHECK(b.package == a.package);
    CHECK(b.version_code == a.version_code);
    CHECK(b.min_sdk == a.min_sdk);
    CHECK(b.target_sdk == a.target_sdk);
    CHECK(b.native_libraries == a.native_libraries);
    REQUIRE(b.launch_filters.size() == a.launch_filters.size());
    for (std::size_t i = 0; i < a.launch_filters.size(); ++i) {
      CHECK(b.launch_filters[i].alias == a.launch_filters[i].alias);
      CHECK(b.launch_filters[i].categories == a.launch_filters[i].categories);
    }
    // A second pass is byte-identical: the writer's layout is stable.
    CHECK(android::axml::serialize(android::axml::parse(rewritten)) == rewritten);
  }

  // Namespaces, text, non-ASCII strings and typed values.
  using namespace android::axml;
  Document doc;
  doc.root = android::axml::Node{.name = "manifest"};
  doc.root.namespaces.push_back({"android", std::string(kAndroidNamespace)});
  doc.root.attributes.push_back({.name = "package", .string = "com.example.cafe"});
  doc.root.attributes.push_back({.name = "label", .string = "Caf\xc3\xa9"});
  doc.root.attributes.push_back({.ns = std::string(kAndroidNamespace), .name = "versionCode", .resource_id = 0x0101021b,
                                 .raw = "12", .type = kIntDec, .data = 12});
  auto& app = doc.root.children.emplace_back(android::axml::Node{.name = "application"});
  app.attributes.push_back({.ns = std::string(kAndroidNamespace), .name = "debuggable", .resource_id = 0x0101000f,
                            .type = kBoolean, .data = 0xffffffff});
  app.attributes.push_back({.ns = std::string(kAndroidNamespace), .name = "icon", .resource_id = 0x01010002,
                            .type = kReference, .data = 0x7f080001});
  app.children.push_back(android::axml::Node{.text = true, .value = "\xf0\x9f\x8e\xae text"});
  const auto parsed = parse(serialize(doc));
  REQUIRE(parsed.root.namespaces.size() == 1);
  CHECK(parsed.root.namespaces[0].prefix == "android");
  CHECK(parsed.root.namespaces[0].uri == kAndroidNamespace);
  CHECK(android::axml::text(*parsed.root.attribute(0, "label")) == "Caf\xc3\xa9");
  CHECK(parsed.root.attribute(0x0101021b, "")->data == 12);
  const auto& papp = parsed.root.children.at(0);
  // Written in resource ID order whatever order they were added in.
  REQUIRE(papp.attributes.size() == 2);
  CHECK(papp.attributes[0].resource_id == 0x01010002);
  CHECK(papp.attributes[0].type == kReference);
  CHECK(papp.attributes[0].data == 0x7f080001);
  CHECK(papp.attributes[1].type == kBoolean);
  REQUIRE(papp.children.size() == 1);
  CHECK(papp.children[0].text);
  CHECK(papp.children[0].value == "\xf0\x9f\x8e\xae text");
  CHECK(android::parse_manifest(serialize(doc)).version_code == 12);
  std::vector<std::uint8_t> garbage(64, 0x41);
  CHECK_THROWS(parse(garbage));
}

TEST_CASE("a game's manifest is adapted for the headset's shell before it is installed") {
  const auto original = compile(quest_manifest());
  const auto host = other_host();
  const auto plan = nh::plan(nh::profile(android::parse_manifest(original), quest_entries()), host);
  const auto adapted = nh::adapt_manifest(original, plan);

  // The planner, run again, finds nothing left to add.
  const auto again = nh::plan(nh::profile(android::parse_manifest(adapted), quest_entries()), host);
  CHECK(again.add_categories.empty());
  const auto m = android::parse_manifest(adapted);
  REQUIRE_FALSE(m.launch_filters.empty());
  CHECK(m.launch_filters[0].categories == std::vector<std::string>{kQuestVr, kLauncher, kImmersive});
  CHECK(m.package == "com.example.questgame");
  CHECK(m.min_sdk == 29);

  const auto doc = android::axml::parse(adapted);
  const auto* app = child(doc.root, "application");
  REQUIRE(app);
  const auto* meta = child(*app, "meta-data", "example.vr.mode");
  REQUIRE(meta);
  CHECK(android::axml::text(*meta->attribute(0x01010024, "value")) == "immersive");
  REQUIRE(meta->attributes.size() == 2);
  CHECK(meta->attributes[0].resource_id < meta->attributes[1].resource_id);
  // Existing meta-data is kept.
  CHECK(child(*app, "meta-data", "com.oculus.supportedDevices"));

  // Adapting twice changes nothing more.
  CHECK(nh::adapt_manifest(adapted, plan) == android::axml::serialize(android::axml::parse(adapted)));

  // A value already present is replaced, not duplicated.
  auto replace = plan;
  replace.add_categories.clear();
  replace.set_metadata = {{"com.oculus.supportedDevices", "all"}};
  const auto replaced = android::axml::parse(nh::adapt_manifest(original, replace));
  const auto* rapp = child(replaced.root, "application");
  REQUIRE(rapp);
  int count = 0;
  for (const auto& c : rapp->children)
    if (c.name == "meta-data") ++count;
  CHECK(count == 1);
  CHECK(android::axml::text(*child(*rapp, "meta-data", "com.oculus.supportedDevices")->attribute(0x01010024, "value")) ==
        "all");
}

TEST_CASE("host headset launch categories go to the immersive MAIN filter ahead of a 2D launcher") {
  const char* pico = "com.picovr.intent.category.VR";
  Node dual{"manifest", {text("package", 0, "com.example.mixed")},
            {{"application", {},
              {{"activity", {text("name", kName, ".Phone")}, {filter({kMain}, {kLauncher})}},
               {"activity", {text("name", kName, ".Game")},
                {filter({kMain}, {"android.intent.category.INFO"}), filter({kMain}, {kQuestVr})}}}}}};
  nh::Plan plan;
  plan.add_categories = {pico, kImmersive};
  const auto m = android::parse_manifest(nh::adapt_manifest(compile(dual), plan));
  REQUIRE(m.launch_filters.size() == 3);
  CHECK(m.launch_filters[0].categories == std::vector<std::string>{kLauncher});
  CHECK(m.launch_filters[1].categories == std::vector<std::string>{"android.intent.category.INFO"});
  CHECK(m.launch_filters[2].categories == std::vector<std::string>{kQuestVr, pico, kImmersive});
}

TEST_CASE("the Platform and XR provider starts in the chosen game's process, including through a VR alias") {
  constexpr auto process = 0x01010011u;
  const Attr hidden{"exported", 0x01010010, Attr::boolean, {}, 0};
  const Attr visible{"exported", 0x01010010, Attr::boolean, {}, 1};
  const char* pico = "com.picovr.intent.category.VR";
  Node app{"application", {}, {
      {"activity", {text("name", kName, ".Panel"), visible}, {filter({kMain}, {kLauncher})}},
      {"activity", {text("name", kName, ".Play"), text("process", process, ":engine"), hidden}},
      {"activity-alias", {text("name", kName, ".VR"), text("targetActivity", 0x01010202, ".Play"), visible},
       {filter({kMain}, {kQuestVr})}}}};
  nh::Plan plan;
  plan.platform_broker = true;
  plan.replace.push_back({"libopenxr_loader.so", nh::Supply::openxr_loader});
  SUBCASE("an exported alias and a private target stay that way on Android 12 and later") {
    plan.add_categories = {pico, kImmersive};
  }
  SUBCASE("the host already understands the game's VR category") {}
  SUBCASE("a real VR activity runs outside the application's default process") {
    app.children.pop_back();
    app.children.back().attrs.back() = visible;
    app.children.back().children.push_back(filter({kMain}, {kQuestVr}));
  }
  Node root{"manifest", {text("package", 0, "com.example.dual")},
            {{"uses-sdk", {integer("targetSdkVersion", kTargetSdk, 32)}}, app}};
  for (bool named : {true, false}) {
    const auto adapted = nh::adapt_manifest(compile(root, named), plan);
    const auto m = android::parse_manifest(adapted);
    REQUIRE(m.launch_filters.size() == 2);
    CHECK(m.launch_filters[0].categories == std::vector<std::string>{kLauncher});
    CHECK(m.launch_filters[1].alias == (app.children.size() == 3));
    CHECK(has(m.launch_filters[1].categories, pico) == !plan.add_categories.empty());
    const auto doc = android::axml::parse(adapted);
    const auto* application = child(doc.root, "application");
    REQUIRE(application);
    const auto* provider = child(*application, "provider", nh::kPlatformOpenXrProvider);
    REQUIRE(provider);
    const auto* target = provider->attribute(process, "process");
    REQUIRE(target);
    CHECK(android::axml::text(*target) == ":engine");
    CHECK(nh::adapt_manifest(adapted, plan) == adapted);
  }
}

TEST_CASE("a NativeActivity launched by alias can find its library and entry point") {
  constexpr auto value_id = 0x01010024u;
  auto meta = [&](std::string key, std::string value) {
    return Node{"meta-data", {text("name", kName, key), text("value", value_id, value)}};
  };
  Node app{"application", {}, {
      {"activity", {text("name", kName, "android.app.NativeActivity"), {"exported", 0x01010010, Attr::boolean, {}, 0}},
       {meta("android.app.lib_name", "engine"), meta("android.app.func_name", "start_game"), meta("other", "private")}},
      {"activity-alias", {text("name", kName, ".Play"), text("targetActivity", 0x01010202, "android.app.NativeActivity"),
                          {"exported", 0x01010010, Attr::boolean, {}, 1}},
       {filter({kMain}, {kQuestVr})}}}};
  std::string library = "engine";
  SUBCASE("a missing library name would make Android try libmain.so") {}
  SUBCASE("an alias can explicitly select another library") {
    library = "alternate";
    app.children.back().children.push_back(meta("android.app.lib_name", library));
  }
  nh::Plan plan;
  plan.add_categories = {"com.picovr.intent.category.VR"};
  for (bool named : {true, false}) {
    const auto original = compile({"manifest", {text("package", 0, "example.game")}, {app}}, named);
    auto bytes = nh::adapt_manifest(original, plan);
    const auto doc = android::axml::parse(bytes);
    const auto* application = child(doc.root, "application");
    REQUIRE(application);
    const auto* play = child(*application, "activity-alias", ".Play");
    REQUIRE(play);
    auto value = [&](std::string_view key) {
      auto* item = child(*play, "meta-data", key);
      auto* attr = item ? item->attribute(value_id, "value") : nullptr;
      return attr ? android::axml::text(*attr) : std::string();
    };
    CHECK(value("android.app.lib_name") == library);
    CHECK(value("android.app.func_name") == "start_game");
    CHECK(value("other").empty());
    CHECK(nh::adapt_manifest(bytes, plan) == bytes);
    const auto hosted = nh::player_manifest(compile(player_template()), original, plan,
        android::player_package("example.game"), android::parse_manifest(original), false);
    const auto player = android::axml::parse(hosted);
    const auto* installed = child(player.root, "application");
    REQUIRE(installed);
    play = child(*installed, "activity", "android.app.NativeActivity");
    REQUIRE(play);
    CHECK(value("android.app.lib_name") == library);
    CHECK(value("android.app.func_name") == "start_game");
  }
}

TEST_CASE("when only an alias launches, the activity it names gets the launch filter") {
  Node alias_only{"manifest", {text("package", 0, "com.example.alias")},
                  {{"application", {},
                    {{"activity", {text("name", kName, ".Main")}, {filter({"android.intent.action.VIEW"}, {})}},
                     {"activity-alias", {text("name", kName, ".Launch"), text("targetActivity", 0x01010202, ".Main")},
                      {filter({kMain}, {kLauncher})}}}}}};
  nh::Plan plan;
  plan.add_categories = {kLauncher, kImmersive};
  const auto m = android::parse_manifest(nh::adapt_manifest(compile(alias_only), plan));
  REQUIRE(m.launch_filters.size() == 2);
  CHECK(m.launch_filters[0].alias == false);
  CHECK(m.launch_filters[0].categories == std::vector<std::string>{kLauncher, kImmersive});

  Node none{"manifest", {text("package", 0, "com.example.none")}, {{"application"}}};
  CHECK_THROWS(nh::adapt_manifest(compile(none), plan));
  // Meta-data alone needs no activity.
  nh::Plan meta_only;
  meta_only.set_metadata = {{"k", "v"}};
  CHECK_NOTHROW(nh::adapt_manifest(compile(none), meta_only));
}

namespace {
// A minimal ELF64 shared object: its dynamic symbol table defines `defined`,
// imports `imported`, and DT_SONAME is `so`.
std::vector<std::uint8_t> elf64(const std::vector<std::string>& defined, const std::string& imported,
                                const std::string& so, const std::vector<std::string>& needed = {}) {
  std::string strings(1, '\0');
  auto add = [&](const std::string& s) {
    const auto at = std::uint32_t(strings.size());
    strings += s;
    strings += '\0';
    return at;
  };
  std::vector<std::uint8_t> symbols(24, 0);  // the null symbol
  auto symbol = [&](const std::string& name, bool define) {
    std::uint8_t sym[24]{};
    const auto at = add(name);
    std::memcpy(sym, &at, 4);
    sym[4] = std::uint8_t((1 << 4) | 2);  // GLOBAL FUNC
    const std::uint16_t section = define ? 4 : 0;
    std::memcpy(sym + 6, &section, 2);
    symbols.insert(symbols.end(), sym, sym + 24);
  };
  for (const auto& name : defined) symbol(name, true);
  symbol(imported, false);
  const auto soname_at = add(so);
  std::vector<std::uint8_t> dynamic;
  auto entry = [&](std::uint64_t tag, std::uint64_t value) {
    const auto at = dynamic.size();
    dynamic.resize(at + 16);
    std::memcpy(dynamic.data() + at, &tag, 8);
    std::memcpy(dynamic.data() + at + 8, &value, 8);
  };
  entry(14, soname_at);  // DT_SONAME
  for (const auto& name : needed) entry(1, add(name));  // DT_NEEDED
  entry(0, 0);  // DT_NULL
  std::vector<std::uint8_t> out(64, 0);
  auto put = [&](std::size_t at, std::uint64_t v, int size) { std::memcpy(out.data() + at, &v, std::size_t(size)); };
  const auto dynsym_off = out.size();
  out.insert(out.end(), symbols.begin(), symbols.end());
  const auto dynstr_off = out.size();
  out.insert(out.end(), strings.begin(), strings.end());
  while (out.size() % 8) out.push_back(0);
  const auto dynamic_off = out.size();
  out.insert(out.end(), dynamic.begin(), dynamic.end());
  const auto sections_off = out.size();
  out.resize(out.size() + 5 * 64, 0);  // null, dynsym, dynstr, dynamic, text
  std::memcpy(out.data(), "\x7f" "ELF\x02\x01\x01", 7);
  put(0x10, 3, 2);  // ET_DYN
  put(0x12, 183, 2);
  put(0x28, sections_off, 8);
  put(0x3a, 64, 2);
  put(0x3c, 5, 2);
  auto section = [&](int index, std::uint32_t type, std::uint64_t offset, std::uint64_t size, std::uint32_t link,
                     std::uint64_t entry) {
    const auto at = sections_off + std::size_t(index) * 64;
    put(at + 4, type, 4);
    put(at + 0x18, offset, 8);
    put(at + 0x20, size, 8);
    put(at + 0x28, link, 4);
    put(at + 0x38, entry, 8);
  };
  section(1, 11, dynsym_off, symbols.size(), 2, 24);
  section(2, 3, dynstr_off, strings.size(), 0, 0);
  section(3, 6, dynamic_off, dynamic.size(), 2, 16);
  section(4, 1, 0, 0, 0, 0);
  return out;
}
}  // namespace

TEST_CASE("a library's exports and soname are read from its ELF") {
  const auto library = elf64({"ovr_PlatformInitializeAndroid", "ovr_Message_GetType"}, "malloc", "libRenamed.so");
  const auto names = android::elf::exports(library);
  CHECK(names == std::vector<std::string>{"ovr_PlatformInitializeAndroid", "ovr_Message_GetType"});
  CHECK(android::elf::soname(library) == "libRenamed.so");
  CHECK(nh::is_platform_loader(names));
  CHECK_FALSE(nh::is_platform_loader(android::elf::exports(elf64({"Java_com_example_Main"}, "ovr_Foo", "libx.so"))));
  std::vector<std::uint8_t> garbage(80, 0x7f);
  CHECK(android::elf::exports(garbage).empty());
  CHECK(android::elf::soname(garbage).empty());
  CHECK_FALSE(android::elf::needs(garbage, "libc.so"));
}

TEST_CASE("only an ARM64 Spatial SDK that links Horizon audio on PICO gets the unavailable service") {
  const std::string audio(nh::kHorizonAudio);
  const std::string sdk = "libMetaSpatialSDKSpatialAudio.so";
  const auto library = elf64({}, "HzSpatialAudioStreamObject_create", sdk, {"liblog.so", audio, "libc.so"});
  CHECK(android::elf::needs(library, audio));
  CHECK_FALSE(android::elf::needs(library, sdk));  // DT_SONAME
  CHECK_FALSE(android::elf::needs(library, "libhzos.meta"));
  CHECK_FALSE(android::elf::needs(elf64({}, audio, sdk), audio));

  const auto path = fs::temp_directory_path() /
      ("venture-audio-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".apk");
  mz_zip_archive z{};
  REQUIRE(mz_zip_writer_init_file(&z, paths::utf8(path).c_str(), 0));
  const auto manifest = compile(quest_manifest());
  REQUIRE(mz_zip_writer_add_mem(&z, "AndroidManifest.xml", manifest.data(), manifest.size(), MZ_DEFAULT_COMPRESSION));
  REQUIRE(mz_zip_writer_add_mem(&z, ("lib/arm64-v8a/" + sdk).c_str(), library.data(), library.size(), MZ_DEFAULT_COMPRESSION));
  REQUIRE(mz_zip_writer_finalize_archive(&z));
  REQUIRE(mz_zip_writer_end(&z));
  auto apk = nh::profile(path);
  std::error_code ec;
  fs::remove(path, ec);
  REQUIRE(apk.needs_horizon_audio);
  CHECK_FALSE(nh::plan(apk, other_host()).horizon_audio_fallback);
  auto pico = other_host();
  nh::complete_launch_markers(pico, "PICO", "", "");
  CHECK(nh::plan(apk, pico).horizon_audio_fallback);
  pico.launch_categories.clear();
  pico.xr_extensions.emplace("XR_BD_controller_interaction", 2);
  CHECK(nh::plan(apk, pico).horizon_audio_fallback);
  pico.vrapi = true;
  CHECK_FALSE(nh::plan(apk, pico).horizon_audio_fallback);
  pico.vrapi = false;
  apk.slices["arm64-v8a"].push_back(audio);
  CHECK_FALSE(nh::plan(apk, pico).horizon_audio_fallback);
  apk.slices["arm64-v8a"].pop_back();
  apk.slices["armeabi-v7a"] = {sdk};
  pico.abis = {"armeabi-v7a"};
  CHECK_FALSE(nh::plan(apk, pico).horizon_audio_fallback);
  pico.abis = {"arm64-v8a"};
  apk.needs_horizon_audio = false;
  CHECK_FALSE(nh::plan(apk, pico).horizon_audio_fallback);
}

TEST_CASE("a renamed copy of the platform loader becomes an alias of Venture's one instance") {
  auto apk = nh::profile(android::parse_manifest(compile(quest_manifest())), quest_entries());
  apk.slices["arm64-v8a"].push_back("libOVRPlatformRenamed.so");
  apk.platform_copies["arm64-v8a"] = {"libOVRPlatformRenamed.so"};
  const auto plan = nh::plan(apk, other_host());
  REQUIRE(plan.replace.size() == 3);
  CHECK(plan.replace[2].library == "libOVRPlatformRenamed.so");
  CHECK(plan.replace[2].with == nh::Supply::platform_alias);
  CHECK(plan.platform_broker);
  // A Meta headset keeps the game's own copies.
  const auto meta = nh::plan(apk, meta_host());
  CHECK(meta.replace.empty());
  CHECK_FALSE(meta.platform_broker);
}

TEST_CASE("a Quest game's Meta XR permissions become the ones the headset defines") {
  // As the XREAL Aura's Android XR defines them (dumpsys package permissions, 14-dec).
  const std::vector<std::string> aura = {
      "android.permission.HAND_TRACKING",          "android.permission.EYE_TRACKING_COARSE",
      "android.permission.EYE_TRACKING_FINE",      "android.permission.FACE_TRACKING",
      "android.permission.SCENE_UNDERSTANDING_COARSE", "android.permission.SCENE_UNDERSTANDING_FINE",
      "com.android.extensions.xr.BODY_TRACKING"};
  // What Synth Riders and Puzzling Places ask.
  const std::vector<std::string> synth = {"com.oculus.permission.BODY_TRACKING", "android.permission.RECORD_AUDIO",
                                          "com.oculus.permission.USE_ANCHOR_API", "com.oculus.permission.USE_SCENE",
                                          "com.oculus.permission.HAND_TRACKING", "com.oculus.permission.RENDER_MODEL",
                                          "com.oculus.permission.BOUNDARY_VISIBILITY"};
  const std::vector<std::string> puzzling = {
      "com.oculus.permission.HAND_TRACKING", "com.oculus.permission.EYE_TRACKING",
      "com.oculus.permission.USE_ANCHOR_API", "com.oculus.permission.IMPORT_EXPORT_IOT_MAP_DATA",
      "com.oculus.permission.BOUNDARY_VISIBILITY", "com.oculus.permission.USE_COLOCATION_DISCOVERY_API"};
  CHECK(nh::xr_permissions(synth, aura) ==
        std::vector<std::string>{"android.permission.HAND_TRACKING", "com.android.extensions.xr.BODY_TRACKING",
                                 "android.permission.SCENE_UNDERSTANDING_COARSE",
                                 "android.permission.SCENE_UNDERSTANDING_FINE"});
  CHECK(nh::xr_permissions(puzzling, aura) ==
        std::vector<std::string>{"android.permission.HAND_TRACKING", "android.permission.EYE_TRACKING_FINE",
                                 "android.permission.EYE_TRACKING_COARSE",
                                 "android.permission.SCENE_UNDERSTANDING_COARSE"});
  // A phone defines none: a game there is left as it is.
  CHECK(nh::xr_permissions(synth, {}).empty());
  // The body's permission by the name the headset defines, the docs' one where that is it.
  CHECK(nh::xr_permissions(synth, std::vector<std::string>{"android.permission.BODY_TRACKING"}) ==
        std::vector<std::string>{"android.permission.BODY_TRACKING"});
  // Every name the table gives is one a headset is asked about.
  const auto names = nh::xr_permission_names();
  for (const auto& name : aura) CHECK(std::ranges::find(names, name) != names.end());
}

TEST_CASE("PICO hand geometry depends on the game's required feature and the runtime's actual joints") {
  auto apk = nh::profile(android::parse_manifest(compile(quest_manifest())), quest_entries());
  constexpr auto aim = "XR_FB_hand_tracking_aim", mesh = "XR_FB_hand_tracking_mesh";
  auto host = other_host();
  apk.permissions.emplace_back("com.oculus.permission.HAND_TRACKING");
  host.xr_extensions.emplace("XR_BD_controller_interaction", 2);
  CHECK_FALSE(has(nh::plan(apk, host).layer_extensions, aim));
  apk.required_features.emplace_back("oculus.software.handtracking");
  const auto tracked = nh::plan(apk, host);
  CHECK(has(tracked.layer_extensions, aim));
  CHECK(has(tracked.layer_extensions, mesh));
  CHECK(has(tracked.layer_extensions, "XR_FB_hand_tracking_capsules"));
  CHECK(tracked.xr_permissions.empty());
  host.xr_extensions.emplace(mesh, 3);
  CHECK_FALSE(has(nh::plan(apk, host).layer_extensions, mesh));
  CHECK(has(nh::plan(apk, host).layer_extensions, aim));
  host.xr_extensions.erase("XR_BD_controller_interaction");
  CHECK_FALSE(has(nh::plan(apk, host).layer_extensions, aim));
  host.xr_extensions.emplace("XR_BD_controller_interaction", 2);
  host.xr_extensions.erase("XR_EXT_hand_tracking");
  CHECK_FALSE(has(nh::plan(apk, host).layer_extensions, aim));
}

TEST_CASE("PICO Surface queue hints require a native KHR provider and Venture's layer") {
  const auto apk = nh::profile(android::parse_manifest(compile(quest_manifest())), quest_entries());
  constexpr auto hints = "XR_FB_android_surface_swapchain_create";
  auto host = other_host();
  host.xr_extensions.emplace("XR_KHR_android_surface_swapchain", 4);
  CHECK_FALSE(has(nh::plan(apk, host).layer_extensions, hints));
  host.xr_extensions.emplace("XR_BD_controller_interaction", 2);
  CHECK(has(nh::plan(apk, host).layer_extensions, hints));
  host.vrapi = true;
  CHECK_FALSE(has(nh::plan(apk, host).layer_extensions, hints));
  host.vrapi = false;
  host.xr_extensions.emplace(hints, 1);
  CHECK_FALSE(has(nh::plan(apk, host).layer_extensions, hints));
  host.xr_extensions.erase(hints);
  host.xr_extensions.erase("XR_KHR_android_surface_swapchain");
  CHECK_FALSE(has(nh::plan(apk, host).layer_extensions, hints));
}

TEST_CASE("PICO's room provider and spatial permission are offered only to scene apps") {
  auto apk = nh::profile(android::parse_manifest(compile(quest_manifest())), quest_entries());
  nh::HostProfile host{.abis = {"arm64-v8a", "armeabi-v7a"}, .android_api = 34, .xr_api_minor = 1,
                       .xr_extensions = {{"XR_KHR_opengl_es_enable", 10}, {"XR_EXT_future", 1},
                                         {"XR_BD_controller_interaction", 2}, {"XR_BD_spatial_sensing", 1},
                                         {"XR_BD_spatial_scene", 1}, {"XR_FB_foveation", 1},
                                         {"XR_FB_swapchain_update_state", 3}, {"XR_FB_display_refresh_rate", 1}}};
  nh::complete_launch_markers(host, "PICO", "", "");
  constexpr auto permission = "com.picovr.permission.SPATIAL_DATA";
  const auto names = nh::xr_permission_names();
  CHECK(std::ranges::find(names, permission) != names.end());
  host.xr_permissions = {permission};
  apk.permissions = {"com.oculus.permission.USE_ANCHOR_API"};
  const auto anchors = nh::plan(apk, host);
  CHECK_FALSE(anchors.pico_scene);
  CHECK(anchors.xr_permissions.empty());
  CHECK(has(anchors.layer_extensions, "XR_FB_spatial_entity"));
  CHECK_FALSE(has(anchors.layer_extensions, "XR_FB_scene"));
  apk.permissions.emplace_back("com.oculus.permission.USE_SCENE");
  const auto scene = nh::plan(apk, host);
  REQUIRE(scene.pico_scene);
  namespace check = venture::launcher::headset;
  check::GameFacts game{.apk = apk, .installed_version = 7, .signed_by_venture = true, .adapted_current = true};
  CHECK(check::describe_game(game, host).find("spatial data permission") == std::string::npos);
  game.spatial_permission = false;
  CHECK(check::describe_game(game, host).find("PICO spatial data permission granted: no") != std::string::npos);
  game.spatial_permission = true;
  CHECK(check::describe_game(game, host).find("PICO spatial data permission granted: yes") != std::string::npos);
  CHECK(check::describe_game(game, other_host()).find("spatial data permission") == std::string::npos);
  CHECK(scene.xr_permissions == std::vector<std::string>{permission});
  CHECK(has(scene.layer_extensions, "XR_FB_scene"));
  CHECK(has(scene.layer_extensions, "XR_FB_scene_capture"));
  CHECK(has(scene.layer_extensions, "XR_FB_spatial_entity_container"));
  CHECK_FALSE(has(scene.layer_extensions, "XR_META_spatial_entity_mesh"));
  CHECK_FALSE(has(scene.layer_extensions, "XR_FB_foveation"));
  CHECK_FALSE(has(scene.layer_extensions, "XR_FB_display_refresh_rate"));
  const auto manifest = android::parse_manifest(nh::adapt_manifest(compile(quest_manifest()), scene));
  CHECK(has(manifest.permissions, permission));
  SUBCASE("missing Android permission") { host.xr_permissions.clear(); }
  SUBCASE("the host also supports meshes") {
    host.xr_extensions.emplace("XR_BD_spatial_mesh", 1);
    CHECK(has(nh::plan(apk, host).layer_extensions, "XR_META_spatial_entity_mesh"));
    return;
  }
  SUBCASE("no access to the provider's futures") { host.xr_extensions.erase("XR_EXT_future"); }
  SUBCASE("Meta's own spatial handles") { host.xr_extensions.emplace("XR_FB_spatial_entity", 3); }
  SUBCASE("the game itself declares PICO's permission") {
    apk.permissions.emplace_back(permission);
    CHECK(nh::plan(apk, host).pico_scene);
    CHECK(nh::plan(apk, host).xr_permissions.empty());
    return;
  }
  CHECK_FALSE(nh::plan(apk, host).pico_scene);
  CHECK(nh::plan(apk, host).xr_permissions.empty());
}

TEST_CASE("a game asking Meta's XR permissions is given the headset's own, declared in its manifest") {
  auto manifest = quest_manifest();
  manifest.children.insert(manifest.children.begin(),
                           {{"uses-permission", {text("name", kName, "com.oculus.permission.HAND_TRACKING")}},
                            {"uses-permission-sdk-23", {text("name", kName, "com.oculus.permission.USE_SCENE")}},
                            {"uses-permission", {text("name", kName, "com.oculus.permission.BOUNDARY_VISIBILITY")}}});
  const auto original = compile(manifest);
  const auto parsed = android::parse_manifest(original);
  CHECK(parsed.permissions == std::vector<std::string>{"com.oculus.permission.HAND_TRACKING",
                                                       "com.oculus.permission.USE_SCENE",
                                                       "com.oculus.permission.BOUNDARY_VISIBILITY"});
  const auto apk = nh::profile(parsed, quest_entries());
  auto host = other_host();
  host.xr_permissions = {"android.permission.HAND_TRACKING", "android.permission.SCENE_UNDERSTANDING_COARSE"};
  const auto plan = nh::plan(apk, host);
  CHECK(plan.xr_permissions == std::vector<std::string>{"android.permission.HAND_TRACKING",
                                                         "android.permission.SCENE_UNDERSTANDING_COARSE"});
  const auto doc = android::axml::parse(nh::adapt_manifest(original, plan));
  CHECK(child(doc.root, "uses-permission", "android.permission.HAND_TRACKING"));
  CHECK(child(doc.root, "uses-permission", "android.permission.SCENE_UNDERSTANDING_COARSE"));
  CHECK_FALSE(child(doc.root, "uses-permission", "android.permission.SCENE_UNDERSTANDING_FINE"));
  // On a Meta headset the game's own permissions are the right ones.
  CHECK(nh::plan(apk, meta_host()).xr_permissions.empty());
  // A game Venture adds no start-up code to could not ask them.
  auto flat = apk;
  flat.slices = {{"arm64-v8a", {"libmain.so"}}};
  CHECK(nh::plan(flat, host).xr_permissions.empty());
  // A game that declares one of the headset's own already asks it itself: Venture adds and asks only the other.
  auto own = apk;
  own.permissions.push_back("android.permission.HAND_TRACKING");
  CHECK(nh::plan(own, host).xr_permissions == std::vector<std::string>{"android.permission.SCENE_UNDERSTANDING_COARSE"});
}

TEST_CASE("a game asks the XR permissions Venture added once each, and a denial stands") {
  const std::vector<std::string> added{"android.permission.HAND_TRACKING", "android.permission.SCENE_UNDERSTANDING_COARSE"};
  std::vector<std::string> asked;
  // First launch: neither is held, both are asked.
  auto ask = nh::xr_permissions_to_ask(added, added, asked);
  CHECK(ask == added);
  asked.insert(asked.end(), ask.begin(), ask.end());
  // The player allowed hands and denied the scene: the second launch asks nothing.
  const std::vector<std::string> denied{"android.permission.SCENE_UNDERSTANDING_COARSE"};
  CHECK(nh::xr_permissions_to_ask(added, denied, asked).empty());
  // An update asks a new Meta permission: only the new one is asked.
  auto updated = added;
  updated.push_back("android.permission.EYE_TRACKING_FINE");
  const std::vector<std::string> missing{"android.permission.SCENE_UNDERSTANDING_COARSE", "android.permission.EYE_TRACKING_FINE"};
  CHECK(nh::xr_permissions_to_ask(updated, missing, asked) == std::vector<std::string>{"android.permission.EYE_TRACKING_FINE"});
  // A permission the game declares itself is not among those Venture added, so it is never asked for it.
  CHECK(nh::xr_permissions_to_ask({}, missing, {}).empty());
}

TEST_CASE("a game using only Venture XR gets settings without a Platform connection") {
  nh::Plan plan;
  plan.replace.push_back({"libopenxr_loader.so", nh::Supply::openxr_loader});
  const auto doc = android::axml::parse(nh::adapt_manifest(compile(quest_manifest()), plan));
  const auto* app = child(doc.root, "application");
  REQUIRE(app);
  CHECK(child(*app, "provider", nh::kOpenXrProvider));
  CHECK_FALSE(child(*app, "provider", nh::kSettingsProvider));
  CHECK_FALSE(child(*app, "provider", nh::kPlatformProvider));
  CHECK_FALSE(child(doc.root, "uses-permission", "android.permission.INTERNET"));
}

TEST_CASE("a game with Venture's platform loader declares its provider and may reach the Venture app") {
  const auto original = compile(quest_manifest());
  nh::Plan plan;
  plan.platform_broker = true;
  const auto adapted = nh::adapt_manifest(original, plan);
  const auto doc = android::axml::parse(adapted);
  CHECK(child(doc.root, "uses-permission", "android.permission.INTERNET"));
  const auto* queries = child(doc.root, "queries");
  REQUIRE(queries);
  CHECK(child(*queries, "package", nh::kVenturePackage));
  const auto* app = child(doc.root, "application");
  REQUIRE(app);
  const auto* provider = child(*app, "provider", nh::kPlatformProvider);
  REQUIRE(provider);
  CHECK(android::axml::text(*provider->attribute(0x01010018, "authorities")) ==
        "com.example.questgame.venture_platform");
  const auto* exported = provider->attribute(0x01010010, "exported");
  REQUIRE(exported);
  CHECK(exported->type == android::axml::kBoolean);
  CHECK(exported->data == 0);
  // Attributes stay in resource-ID order, as Android's parser needs.
  for (std::size_t i = 1; i < provider->attributes.size(); ++i)
    CHECK(provider->attributes[i - 1].resource_id < provider->attributes[i].resource_id);
  // The new elements come before <application>.
  std::vector<std::string> order;
  for (const auto& c : doc.root.children) order.push_back(c.name);
  CHECK(std::ranges::find(order, "queries") < std::ranges::find(order, "application"));
  // The manifest still reads, and adapting again adds nothing.
  CHECK(android::parse_manifest(adapted).package == "com.example.questgame");
  CHECK(nh::adapt_manifest(adapted, plan) == android::axml::serialize(android::axml::parse(adapted)));
}

TEST_CASE("a native-only game loads the Java startup provider added by an adaptation") {
  constexpr auto has_code = 0x0101000cu;
  Node root{"manifest", {text("package", 0, "com.example.nativegame")},
            {{"application", {{"hasCode", has_code, Attr::boolean, {}, 0}},
              {{"activity", {text("name", kName, "android.app.NativeActivity")}, {filter({kMain}, {kQuestVr})}}}}}};
  for (bool named : {true, false}) {
    const auto xml = compile(root, named);
    for (auto kind : {nh::Supply::platform, nh::Supply::openxr_loader, nh::Supply::vrapi}) {
      nh::Plan plan;
      plan.platform_broker = kind == nh::Supply::platform;
      if (!plan.platform_broker) plan.replace.push_back({"", kind});
      const auto adapted = nh::adapt_manifest(xml, plan);
      const auto doc = android::axml::parse(adapted);
      const auto* app = child(doc.root, "application");
      REQUIRE(app);
      const auto* code = app->attribute(has_code, "hasCode");
      REQUIRE(code);
      CHECK(code->type == android::axml::kBoolean);
      CHECK(code->data != 0);
      if (kind == nh::Supply::vrapi) CHECK(child(*app, "provider", nh::kSettingsProvider));
      CHECK(nh::adapt_manifest(adapted, plan) == adapted);
    }
    // A shell-only change must not make Android expect a missing classes.dex.
    nh::Plan shell;
    shell.add_categories = {kImmersive};
    const auto doc = android::axml::parse(nh::adapt_manifest(xml, shell));
    const auto* app = child(doc.root, "application");
    REQUIRE(app);
    REQUIRE(app->attribute(has_code, "hasCode"));
    CHECK(app->attribute(has_code, "hasCode")->data == 0);
  }
}

namespace {
// A dex file whose class_defs define `names` (type descriptors).
std::vector<std::uint8_t> dex_file(const std::vector<std::string>& names) {
  const auto n = std::uint32_t(names.size());
  const std::uint32_t string_ids = 0x70, type_ids = string_ids + 4 * n, class_defs = type_ids + 4 * n;
  std::vector<std::uint8_t> out(class_defs + 32 * n, 0);
  auto put = [&](std::size_t at, std::uint32_t v) { std::memcpy(out.data() + at, &v, 4); };
  std::memcpy(out.data(), "dex\n035", 8);
  put(0x38, n);
  put(0x3c, string_ids);
  put(0x40, n);
  put(0x44, type_ids);
  put(0x60, n);
  put(0x64, class_defs);
  for (std::uint32_t i = 0; i < n; ++i) {
    put(string_ids + 4 * i, std::uint32_t(out.size()));
    out.push_back(std::uint8_t(names[i].size()));
    out.insert(out.end(), names[i].begin(), names[i].end());
    out.push_back(0);
    put(type_ids + 4 * i, i);
    put(class_defs + 32 * i, i);
  }
  return out;
}

// A dex file defining each class with its superclass ("" for none).
std::vector<std::uint8_t> dex_with_parents(const std::vector<std::pair<std::string, std::string>>& classes) {
  std::vector<std::string> types;
  auto type = [&](const std::string& name) {
    const auto it = std::ranges::find(types, name);
    if (it != types.end()) return std::uint32_t(it - types.begin());
    types.push_back(name);
    return std::uint32_t(types.size() - 1);
  };
  std::vector<std::pair<std::uint32_t, std::uint32_t>> defs;
  for (const auto& [name, parent] : classes) {
    const auto self = type(name);
    defs.emplace_back(self, parent.empty() ? 0xffffffffu : type(parent));
  }
  const auto n = std::uint32_t(types.size()), count = std::uint32_t(defs.size());
  const std::uint32_t string_ids = 0x70, type_ids = string_ids + 4 * n, class_defs = type_ids + 4 * n;
  std::vector<std::uint8_t> out(class_defs + 32 * count, 0);
  auto put = [&](std::size_t at, std::uint32_t v) { std::memcpy(out.data() + at, &v, 4); };
  std::memcpy(out.data(), "dex\n035", 8);
  put(0x38, n);
  put(0x3c, string_ids);
  put(0x40, n);
  put(0x44, type_ids);
  put(0x60, count);
  put(0x64, class_defs);
  for (std::uint32_t i = 0; i < n; ++i) {
    put(string_ids + 4 * i, std::uint32_t(out.size()));
    out.push_back(std::uint8_t(types[i].size()));
    out.insert(out.end(), types[i].begin(), types[i].end());
    out.push_back(0);
    put(type_ids + 4 * i, i);
  }
  for (std::uint32_t i = 0; i < count; ++i) {
    put(class_defs + 32 * i, defs[i].first);
    put(class_defs + 32 * i + 8, defs[i].second);
  }
  return out;
}

fs::path temp_file(const std::string& suffix) {
  return fs::temp_directory_path() /
         ("venture-native-host-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + suffix);
}

TEST_CASE("headset activity includes only current, bounded, non-identifying game events") {
  using venture::launcher::headset::describe_activity;
  const auto obb = temp_file("-obb");
  const auto folder = obb / "venture";
  fs::create_directories(folder);
  const auto settings = obb / "venture-settings.json";
  const auto layer = folder / "questlayer.log";
  std::ofstream(layer) << "[00:00:00.001] projection frame accepted\n";
  CHECK(describe_activity(obb).empty());
  std::ofstream(settings) << "{}";
  const auto start = fs::last_write_time(settings);
  fs::last_write_time(layer, start - std::chrono::seconds(5));
  CHECK(describe_activity(obb) == "Game records since last setup: none\n");
  std::ofstream(folder / "platform.log") << "private\n";
  CHECK(describe_activity(obb) == "Game records since last setup: Platform log\n");
  std::ofstream(folder / "platform.log")
      << "[ovrplatform] ovr_Entitlement_GetIsViewerEntitled request=1 type=0x186b58b1\n"
      << "[ovrplatform] ovr_Private request=2 type=0x1234 error=-20000\n"
      << "[ovrplatform] ovr_User_GetBlockedUsers request=3 type=0x7d201556 error=-20000\n"
      << "[ovrplatform] ovr_User_GetBlockedUsers request=4 type=0x7d201556 error=-20000\n";
  CHECK(describe_activity(obb) == "Game records since last setup: Platform log, ovr_User_GetBlockedUsers unsupported\n");
  std::ofstream(folder / "platform.log") << "[ovrplatform] ovr_User_GetBlockedUsers request=1 type=0x7d201556\n";
  const auto loader = folder / "openxr-loader.log";
  for (const char* marker : {"initialized", "no application", "initialization failed", "link failed"}) {
    std::ofstream(loader) << marker;
    CHECK(describe_activity(obb) == std::string("Game records since last setup: Platform log, OpenXR loader ") +
          marker + "\n");
  }
  std::ofstream(loader) << "initialized\nprivate";
  CHECK(describe_activity(obb) == "Game records since last setup: Platform log\n");
  std::ofstream(loader) << "initialized";
  fs::last_write_time(loader, start - std::chrono::seconds(5));
  CHECK_FALSE(describe_activity(obb).contains("OpenXR loader"));
  const auto steps = folder / "launch.log";
  std::ofstream(steps) << "resources mounted\nprivate\nactivity created\nactivity resumed\n"
                       << std::string(4096, 'x') << "activity destroyed";
  CHECK(describe_activity(obb).contains("activity created"));
  CHECK(describe_activity(obb).contains("activity resumed"));
  CHECK_FALSE(describe_activity(obb).contains("private"));
  CHECK_FALSE(describe_activity(obb).contains("activity destroyed"));
  fs::last_write_time(steps, start - std::chrono::seconds(5));
  CHECK_FALSE(describe_activity(obb).contains("activity resumed"));
  std::ofstream(layer) << "[00:00:00.000] instance creation failed: XR_ERROR_EXTENSION_DEPENDENCY_NOT_ENABLED; private\n";
  CHECK(describe_activity(obb).contains("instance creation failed, XR_ERROR_EXTENSION_DEPENDENCY_NOT_ENABLED"));
  std::ofstream(layer) << "questlayer for arm64-v8a, process 1234\n"
                      << "[00:00:00.000] instance creation failed: XR_ERROR_EXTENSION_NOT_PRESENT; extensions the runtime lacks: private\n"
                      << "[00:00:00.000] instance creation failed: XR_ERROR_INITIALIZATION_FAILED_PRIVATE; extensions the runtime lacks: private\n"
                      << "[00:00:00.000] created on private; answered here: private\n"
                      << "[00:00:00.001] session created\n"
                      << "[00:00:00.001] xrGetSystem entered\n"
                      << "[00:00:00.001] xrGetSystem completed\n"
                      << "[00:00:00.001] xrGetVulkanGraphicsRequirements2KHR returned private\n"
                      << "[00:00:00.001] xrCreateVulkanDeviceKHR entered\n"
                      << "[00:00:00.001] xrPrivateName entered\n"
                      << "[00:00:00.002] scene: room layout available\n"
                      << "[00:00:00.003] xrEndFrame returned XR_ERROR_SWAPCHAIN_RECT_INVALID\n"
                      << "[00:00:00.004] projection frame accepted\n"
                      << "[00:00:00.005] xrCreatePassthroughFB returned private\n"
                      << "[00:00:00.005] shim: kept PICO's default passthrough style\n"
                      << "[00:00:00.005] shim: kept PICO's default Vulkan sampler\n"
                      << "[00:00:00.005] shim: clipped an overlay rectangle to its swapchain\n"
                      << "[00:00:00.005] shim: using PICO's Android Surface queue\n"
                      << "[00:00:00.005] shim: derived hand outputs from PICO joints\n"
                      << "[00:00:00.005] shim: using PICO hand interaction\n"
                      << "[00:00:00.005] shim: removed duplicate PICO instance extensions\n"
                      << "[00:00:00.005] shim: enabled PICO swapchain dependencies\n"
                      << "[00:00:00.005] shim: protected the Android game looper at OpenXR startup\n"
                      << "[00:00:00.005] shim: disabled eye-tracked foveation on PICO 4 Ultra\n"
                      << "[00:00:00.005] shim: skipped PICO 4 Ultra eye foveation query\n"
                      << "[00:00:00.005] shim: skipped inactive eye foveation query on PICO\n"
                      << "[00:00:00.005] shim: mapped 23 bindings to /interaction_profiles/bytedance/pico4_controller\n"
                      << "[00:00:00.005] shim: active translated controller /interaction_profiles/bytedance/pico4s_controller\n"
                      << "[00:00:00.005] shim: active translated controller /private/path\n"
                      << "[00:00:00.005] xrCreateHandTrackerEXT returned private\n"
                      << "[00:00:00.005] xrLocateHandJointsEXT returned private\n"
                      << "[00:00:00.005] xrGetHandMeshFB returned private\n"
                      << "[00:00:00.005] xrCreateSwapchainAndroidSurfaceKHR returned private\n"
                      << "[00:00:00.005] xrPassthroughLayerSetStyleFB returned private\n"
                      << "[00:00:00.005] xrUpdateSwapchainFB returned private\n"
                      << std::string(32768, 'x') << "\n[00:00:00.006] passthrough frame accepted\n";
  const auto text = describe_activity(obb);
  CHECK(text.contains("instance creation failed, XR_ERROR_EXTENSION_NOT_PRESENT, instance created, session created"));
  CHECK_FALSE(text.contains("XR_ERROR_INITIALIZATION_FAILED"));
  CHECK(text.find("session created") != std::string::npos);
  CHECK(text.contains("xrGetSystem completed"));
  CHECK_FALSE(text.contains("xrGetSystem entered"));
  CHECK(text.contains("xrGetVulkanGraphicsRequirements2KHR failed"));
  CHECK(text.contains("xrCreateVulkanDeviceKHR entered"));
  CHECK(text.contains("disabled eye-tracked foveation on PICO 4 Ultra"));
  CHECK(text.contains("skipped PICO 4 Ultra eye foveation query"));
  CHECK(text.contains("skipped inactive eye foveation query on PICO"));
  CHECK(text.contains("PICO 4 Ultra controller active"));
  CHECK_FALSE(text.contains("PICO 4 controller active"));
  CHECK_FALSE(text.contains("/private/path"));
  CHECK_FALSE(text.contains("xrPrivateName"));
  CHECK(text.find("room layout available") != std::string::npos);
  CHECK(text.find("XR_ERROR_SWAPCHAIN_RECT_INVALID") != std::string::npos);
  CHECK(text.find("projection frame accepted") != std::string::npos);
  CHECK(text.find("xrCreatePassthroughFB failed") != std::string::npos);
  CHECK(text.find("kept PICO's default passthrough style") != std::string::npos);
  CHECK(text.find("kept PICO's default Vulkan sampler") != std::string::npos);
  CHECK(text.find("clipped an overlay rectangle") != std::string::npos);
  CHECK(text.find("using PICO's Android Surface queue") != std::string::npos);
  CHECK(text.find("derived hand outputs from PICO joints") != std::string::npos);
  CHECK(text.find("using PICO hand interaction") != std::string::npos);
  CHECK(text.contains("removed duplicate PICO instance extensions"));
  CHECK(text.contains("enabled PICO swapchain dependencies"));
  CHECK(text.find("protected the Android game looper at OpenXR startup") != std::string::npos);
  CHECK(text.find("xrCreateHandTrackerEXT failed") != std::string::npos);
  CHECK(text.find("xrLocateHandJointsEXT failed") != std::string::npos);
  CHECK(text.find("xrGetHandMeshFB failed") != std::string::npos);
  CHECK(text.find("xrCreateSwapchainAndroidSurfaceKHR failed") != std::string::npos);
  CHECK(text.find("xrPassthroughLayerSetStyleFB failed") != std::string::npos);
  CHECK(text.find("xrUpdateSwapchainFB failed") != std::string::npos);
  CHECK(text.find("private") == std::string::npos);
  CHECK(text.find("1234") == std::string::npos);
  CHECK(text.find("passthrough frame accepted") == std::string::npos);
  // Unreal selects the Vulkan device before enumerating views here. Preserve
  // the order even when several events land in the same millisecond.
  std::ofstream(layer) << "[00:00:00.001] xrGetVulkanGraphicsDeviceKHR completed\n"
                       << "[00:00:00.001] xrGetVulkanDeviceExtensionsKHR completed\n"
                       << "[00:00:00.001] xrEnumerateViewConfigurationViews completed\n"
                       << "[00:00:00.002] xrCreateSwapchain returned private\n"
                       << "[00:00:00.003] xrCreateSwapchain completed\n"
                       << "[00:00:00.004] xrBeginSession completed\n"
                       << "[00:00:00.005] xrWaitFrame completed\n"
                       << "[00:00:00.006] xrBeginFrame entered\n";
  CHECK(describe_activity(obb).ends_with(
      "xrGetVulkanGraphicsDeviceKHR completed, xrGetVulkanDeviceExtensionsKHR completed, "
      "xrEnumerateViewConfigurationViews completed, xrCreateSwapchain failed, xrCreateSwapchain completed, "
      "xrBeginSession completed, xrWaitFrame completed, xrBeginFrame entered\n"));
  std::ofstream(layer) << "[00:00:00.000] instance: private probe\n"
                       << "[00:00:00.001] created on private\n"
                       << "[00:00:00.002] xrGetSystem completed\n"
                       << "[00:00:00.003] xrGetVulkanDeviceExtensionsKHR completed\n"
                       << "[00:00:00.004] instance destroyed\n"
                       << "[00:00:00.005] instance: private game\n"
                       << "[00:00:00.006] created on private\n"
                       << "[00:00:00.007] xrGetSystem entered\n";
  CHECK(describe_activity(obb).ends_with(
      "OpenXR layer log, earlier instance closed before session, instance created, xrGetSystem entered\n"));
  fs::remove_all(obb);
}

struct Member {
  std::string name;
  std::vector<std::uint8_t> data;
  bool stored = false;
};
void write_zip(const fs::path& file, const std::vector<Member>& members) {
  mz_zip_archive z{};
  REQUIRE(mz_zip_writer_init_file(&z, paths::utf8(file).c_str(), 0));
  for (const auto& m : members)
    REQUIRE(mz_zip_writer_add_mem(&z, m.name.c_str(), m.data.data(), m.data.size(),
                                  m.stored ? MZ_NO_COMPRESSION : MZ_DEFAULT_COMPRESSION));
  REQUIRE(mz_zip_writer_finalize_archive(&z));
  REQUIRE(mz_zip_writer_end(&z));
}
std::vector<std::uint8_t> bytes_of(std::string_view s) { return {s.begin(), s.end()}; }

// A ResTable_header with one ResTable_package. Resource IDs are fixed
// independently of the UTF-16 package name.
std::vector<std::uint8_t> resources_for(std::string_view name, std::uint8_t id = 0x7f) {
  std::vector<std::uint8_t> table{
      2, 0, 12, 0, 44, 1, 0, 0, 1, 0, 0, 0,  // 12 + 288 bytes
      0, 2, 32, 1, 32, 1, 0, 0, id, 0, 0, 0};
  table.resize(300);
  for (std::size_t i = 0; i < name.size(); ++i) table[24 + i * 2] = std::uint8_t(name[i]);
  return table;
}
}  // namespace

TEST_CASE("the classes a dex file defines are read from its class table") {
  const auto dex = dex_file({"Lcom/example/Main;", "Lcom/oculus/os/AnalyticsEvent;"});
  CHECK(android::dex::classes(dex) == std::vector<std::string>{"Lcom/example/Main;", "Lcom/oculus/os/AnalyticsEvent;"});
  CHECK(android::dex::classes(dex_file({})).empty());
  CHECK_THROWS(android::dex::classes(bytes_of("PK\3\4 not a dex file at all")));
  auto truncated = dex;
  truncated.resize(0x80);
  CHECK_THROWS(android::dex::classes(truncated));
}

TEST_CASE("an app whose own classes extend Android views, or that bundles Compose, uses Android views") {
  using Classes = std::vector<std::pair<std::string, std::string>>;
  auto uses = [](const std::string& package, const std::vector<Member>& members) {
    const auto apk = temp_file(".apk");
    write_zip(apk, members);
    const bool result = android::uses_android_views(apk, package);
    fs::remove(apk);
    return result;
  };
  CHECK(android::dex::class_parents(dex_with_parents({{"Lcom/a/B;", "Ljava/lang/Object;"}, {"Ljava/lang/Object;", ""}})) ==
        Classes{{"Lcom/a/B;", "Ljava/lang/Object;"}, {"Ljava/lang/Object;", ""}});
  // An own class reaching android.widget through the app's own and library classes.
  CHECK(uses("cn.vr4p.player", {{"classes.dex", dex_with_parents({{"Lcn/vr4p/player/ui/Menu;", "Lcn/vr4p/Base;"}})},
                                {"classes2.dex", dex_with_parents({{"Lcn/vr4p/Base;", "Landroidx/appcompat/widget/LinearLayoutCompat;"},
                                                                   {"Landroidx/appcompat/widget/LinearLayoutCompat;", "Landroid/widget/LinearLayout;"}})}}));
  CHECK(uses("com.example.game", {{"classes.dex", dex_with_parents({{"Lcom/example/Panel;", "Landroid/view/View;"}})}}));
  CHECK(uses("app.example", {{"classes.dex", dex_with_parents({{"Landroidx/compose/ui/platform/AndroidComposeView;", "Landroid/view/ViewGroup;"}})}}));
  CHECK(uses("com.store.player", {{"classes.dex", dex_with_parents({
      {"Lcom/video/ui/Panel;", "Landroid/app/Presentation;"},
      {"Lcom/video/ui/Menu;", "Landroid/widget/LinearLayout;"}})}}));
  CHECK_FALSE(uses("com.store.player", {{"classes.dex", dex_with_parents({
      {"Lcom/video/ui/Panel;", "Landroid/app/Presentation;"},
      {"Lcom/other/ui/Menu;", "Landroid/widget/LinearLayout;"}})}}));
  // Engine and library views, a GL surface or a non-view class of its own do not count.
  CHECK_FALSE(uses("com.studio.game", {{"classes.dex", dex_with_parents({{"Lcom/unity3d/player/UnityPlayer;", "Landroid/widget/FrameLayout;"},
                                                                           {"Landroidx/core/widget/NestedScrollView;", "Landroid/widget/FrameLayout;"},
                                                                           {"Lcom/studio/game/Surface;", "Landroid/opengl/GLSurfaceView;"},
                                                                           {"Lcom/studio/game/Main;", "Lcom/unity3d/player/UnityPlayerActivity;"},
                                                                           {"Lcom/studio/game/Watcher;", "Landroid/view/ViewTreeObserver;"}})},
                                       {"assets/classes9.dex", dex_with_parents({{"Lcom/studio/game/Menu;", "Landroid/widget/LinearLayout;"}})}}));
}

TEST_CASE("SDL front ends with app-owned AppCompat activities need a launch panel") {
  auto mode = [](const std::vector<Member>& members) {
    const auto apk = temp_file(".apk");
    write_zip(apk, members);
    const auto result = android::view_mode(apk, "com.example.game");
    fs::remove(apk);
    return result;
  };
  const Member game{"classes.dex", dex_with_parents({
      {"Lcom/example/game/MainActivity;", "Lorg/libsdl/app/SDLActivity;"}})};
  const Member menu{"classes2.dex", dex_with_parents({
      {"Lcom/example/game/LauncherActivity;", "Landroidx/appcompat/app/AppCompatActivity;"}})};
  const Member sdk{"classes2.dex", dex_with_parents({
      {"Lcom/example/ads/AdActivity;", "Landroidx/appcompat/app/AppCompatActivity;"}})};
  CHECK(mode({game, menu}) == android::ViewMode::sdl_menu);
  CHECK(mode({menu, game}) == android::ViewMode::sdl_menu);
  CHECK(mode({game, sdk}) == android::ViewMode::none);
  CHECK(mode({game}) == android::ViewMode::none);
  CHECK(mode({menu}) == android::ViewMode::none);
}

TEST_CASE("an adapted APK keeps the game's entries, drops its signature and aligns stored entries") {
  CHECK(android::stored_alignment("lib/arm64-v8a/libmain.so") == 16384);
  CHECK(android::stored_alignment("resources.arsc") == 4);
  android::ApkEdit edit;
  edit.bytes["AndroidManifest.xml"] = bytes_of("adapted");
  edit.bytes["resources.arsc"] = resources_for("com.example.play");
  edit.bytes["classes2.dex"] = dex_file({"Lorg/venture_emu/game/PlatformInit;"});
  const auto library = temp_file(".so");
  {
    std::ofstream out(library, std::ios::binary);
    out << std::string(5000, 'L');
  }
  edit.files["lib/arm64-v8a/libvrapi.so"] = library;
  CHECK_FALSE(android::kept_from_game("META-INF/MANIFEST.MF", edit));
  CHECK_FALSE(android::kept_from_game("META-INF/CERT.RSA", edit));
  CHECK_FALSE(android::kept_from_game("META-INF/CERT.SF", edit));
  CHECK_FALSE(android::kept_from_game("AndroidManifest.xml", edit));
  CHECK(android::kept_from_game("META-INF/services/x", edit));
  CHECK(android::kept_from_game("assets/data.bin", edit));

  const auto game = temp_file(".apk"), out = temp_file("-adapted.apk");
  write_zip(game, {{"AndroidManifest.xml", bytes_of("original")},
                   {"META-INF/MANIFEST.MF", bytes_of("Manifest-Version: 1.0")},
                   {"META-INF/CERT.RSA", bytes_of("signature")},
                   {"resources.arsc", bytes_of("abc"), true},
                   {"lib/arm64-v8a/libmain.so", std::vector<std::uint8_t>(3000, 'M'), true},
                   {"lib/arm64-v8a/libvrapi.so", bytes_of("meta vrapi"), true},
                   {"assets/big.bin", std::vector<std::uint8_t>(20000, 'B')}});
  android::rewrite_apk(game, edit, out);

  {
    android::Archive result(out);
    std::set<std::string> names;
    for (const auto& e : result.entries()) names.insert(e.name);
    CHECK(names == std::set<std::string>{"AndroidManifest.xml", "classes2.dex", "resources.arsc",
                                         "lib/arm64-v8a/libmain.so", "lib/arm64-v8a/libvrapi.so", "assets/big.bin"});
    CHECK(result.read(*result.find("AndroidManifest.xml")) == bytes_of("adapted"));
    CHECK(result.read(*result.find("resources.arsc")) == resources_for("com.example.play"));
    CHECK(result.read(*result.find("lib/arm64-v8a/libvrapi.so")) == std::vector<std::uint8_t>(5000, 'L'));
    CHECK(result.read(*result.find("lib/arm64-v8a/libmain.so")) == std::vector<std::uint8_t>(3000, 'M'));
    CHECK(result.read(*result.find("assets/big.bin")) == std::vector<std::uint8_t>(20000, 'B'));
    CHECK(android::dex::classes(result.read(*result.find("classes2.dex"))) ==
          std::vector<std::string>{"Lorg/venture_emu/game/PlatformInit;"});
  }

  // Every stored entry's data starts at its alignment.
  {
    mz_zip_archive z{};
    REQUIRE(mz_zip_reader_init_file(&z, paths::utf8(out).c_str(), 0));
    std::ifstream raw(out, std::ios::binary);
    int stored = 0;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&z); ++i) {
      mz_zip_archive_file_stat st;
      REQUIRE(mz_zip_reader_file_stat(&z, i, &st));
      // android:useEmbeddedDex requires uncompressed, aligned DEX files.
      if (std::string_view(st.m_filename) == "classes2.dex" || std::string_view(st.m_filename) == "resources.arsc")
        CHECK(st.m_method == 0);
      if (st.m_method != 0) continue;
      ++stored;
      std::uint8_t header[30];
      raw.seekg(std::streamoff(st.m_local_header_ofs));
      raw.read(reinterpret_cast<char*>(header), 30);
      const auto data = st.m_local_header_ofs + 30 + (header[26] | header[27] << 8) + (header[28] | header[29] << 8);
      CHECK_MESSAGE(data % android::stored_alignment(st.m_filename) == 0, st.m_filename);
    }
    CHECK(stored >= 3);
    mz_zip_reader_end(&z);
  }

  // Stopping throws.
  std::stop_source stop;
  stop.request_stop();
  CHECK_THROWS(android::rewrite_apk(game, edit, out, stop.get_token()));
  std::error_code ec;
  fs::remove(game, ec);
  fs::remove(out, ec);
  fs::remove(library, ec);
}

TEST_CASE("the hosted path is chosen for PICO hardware with Android resources support") {
  auto host = other_host();
  host.launch_categories.emplace_back("com.picovr.intent.category.VR");
  CHECK_FALSE(nh::use_player(host));
  nh::complete_launch_markers(host, "PICO", "", "PICO 4 Ultra");
  CHECK(nh::use_player(host));
  host.android_api = 29;
  CHECK_FALSE(nh::use_player(host));
  host.android_api = 30;
  host.vrapi = true;
  CHECK_FALSE(nh::use_player(host));
  host.vrapi = false;
  host.platform_service = true;
  CHECK_FALSE(nh::use_player(host));
  host.platform_service = false;
  host.abis = {"armeabi-v7a"};
  CHECK_FALSE(nh::use_player(host));
}

TEST_CASE("only the registered Android player can request the original title from the broker") {
  const auto data = temp_file("-registration");
  android::HeadsetGame a{"com.example.one", "1234", "987", 9, "v9", "first"};
  android::HeadsetGame b{"com.example.two", "5678", "765", 7, "v7", "second"};
  android::record_headset_game(data, a);
  const auto player = android::player_package(a.package);
  REQUIRE_FALSE(android::find_player(data, player));
  a.account = "another";
  android::register_player(data, a);
  android::register_player(data, b);
  REQUIRE(android::find_player(data, player) == a);
  CHECK(android::find_player(data, android::player_package(b.package)) == b);
  CHECK(android::find_headset_game(data, a.package)->account == "first");
  CHECK_FALSE(android::find_headset_game(data, player));
  CHECK_FALSE(android::find_player(data, a.package));
  CHECK_FALSE(android::find_player(data, player + "/.."));
  CHECK_THROWS(android::player_package(player));
  android::save_headset_games(data / "players" / player, {b});
  CHECK_FALSE(android::find_player(data, player));
  android::save_headset_games(data / "players" / player, {a, b});
  CHECK_FALSE(android::find_player(data, player));
  fs::remove_all(data);
}

TEST_CASE("the PICO player uses its installed package for expansion assets too") {
  meta::Plan plan;
  plan.package = "com.example.VR";
  plan.version_code = "102";
  plan.files = {{{}, "main.81.com.example.VR.obb", {}, "obb"},
                {{}, "patch.102.com.example.VR.obb", {}, "asset"},
                {{}, "main.102.com.example.VR.obb", {}, "asset"},
                {{}, "overflow1.102.com.example.VR.obb", {}, "asset"},
                {{}, "overflow2.102.com.example.VR.obb", {}, "asset"},
                {{}, "overflow10.87.com.example.VR.obb", {}, "obb"},
                {{}, "main.com.example.VR.obb", {}, "asset"},
                {{}, "patch.com.example.VR.obb", {}, "asset"},
                {{}, "main.81.com.other.VR.obb", {}, "obb"},
                {{}, "overflow.102.com.example.VR.obb", {}, "asset"},
                {{}, "overflowx.102.com.example.VR.obb", {}, "asset"},
                {{}, "overflow1.x.com.example.VR.obb", {}, "asset"},
                {{}, "overflow1.102.com.other.VR.obb", {}, "asset"},
                {{}, "overflow1.102.com.example.VR.obb.zip", {}, "asset"},
                {{}, "overflow1.102.com.example.VR.obb.bak", {}, "asset"},
                {{}, "main.81.com.example.VR.obb.bak", {}, "obb"},
                {{}, "main..com.example.VR.obb", {}, "obb"},
                {{}, "patch.x.com.example.VR.obb", {}, "obb"},
                {{}, "scene.bundle", {}, "asset"}};
  const auto player = android::player_package(plan.package);
  const auto names = android::player_expansions(plan);
  REQUIRE(names.size() == 8);
  CHECK(names.at("main.81.com.example.VR.obb") == "main.81." + player + ".obb");
  CHECK(names.at("patch.102.com.example.VR.obb") == "patch.102." + player + ".obb");
  for (const std::string prefix : {"main.102.", "overflow1.102.", "overflow2.102.", "overflow10.87.", "main.", "patch."})
    CHECK(names.at(prefix + plan.package + ".obb") == prefix + player + ".obb");
  CHECK(plan.files.front().name == "main.81.com.example.VR.obb");
  CHECK(plan.files[1].name == "patch.102.com.example.VR.obb");
  CHECK(plan.files[1].kind == "asset");
  plan.files.push_back({{}, "main.81." + player + ".obb", {}, "asset"});
  CHECK_THROWS(android::player_expansions(plan));
}

TEST_CASE("the player keeps requested VR features optional without importing permissions or other hardware") {
  constexpr auto head = "android.hardware.vr.headtracking";
  constexpr auto passthrough = "com.oculus.feature.PASSTHROUGH";
  auto guest = quest_manifest();
  const auto player = android::player_package("com.example.questgame");
  const auto hosted = [&] {
    const auto xml = compile(guest);
    return android::axml::parse(nh::player_manifest(compile(player_template()), xml, {}, player,
                                                   android::parse_manifest(xml), false));
  };
  CHECK_FALSE(child(hosted().root, "uses-feature", head));
  CHECK_FALSE(child(hosted().root, "uses-feature", passthrough));
  guest.children.push_back({"uses-feature", {text("name", kName, head), integer("version", 0x01010519, 1)}});
  guest.children.push_back({"uses-feature", {text("name", kName, passthrough),
                                             {"required", 0x0101028e, Attr::boolean, {}, 0}}});
  guest.children.push_back({"uses-feature", {text("name", kName, "android.hardware.camera")}});
  guest.children.push_back({"uses-permission", {text("name", kName, "android.permission.CAMERA")}});
  const auto doc = hosted();
  for (const auto* name : {head, passthrough}) {
    CAPTURE(std::string_view(name));
    const auto* feature = child(doc.root, "uses-feature", name);
    REQUIRE(feature);
    REQUIRE(feature->attribute(0x0101028e, "required"));
    CHECK(feature->attribute(0x0101028e, "required")->data == 0);
  }
  const auto* version = child(doc.root, "uses-feature", head)->attribute(0x01010519, "version");
  REQUIRE(version);
  CHECK(version->data == 1);
  CHECK_FALSE(child(doc.root, "uses-feature", "android.hardware.camera"));
  CHECK_FALSE(child(doc.root, "uses-permission", "android.permission.CAMERA"));
}

TEST_CASE("the player lets a splash activity open its engine without exporting any extra components") {
  const auto player = android::player_package("com.example.questgame");
  auto guest = quest_manifest();
  auto& parts = guest.children[1].children;
  parts[2].attrs[0].value = ".Splash";
  parts.push_back({"activity",
                   {text("name", kName, ".Engine"), text("process", 0x01010011, ":other"),
                    {"exported", 0x01010010, Attr::boolean, {}, 1}, integer("configChanges", 0x0101001f, 42)},
                   {filter({kMain}, {kLauncher}),
                    {"meta-data", {text("name", kName, "android.app.lib_name"), text("value", 0x01010024, "engine")}},
                    {"meta-data", {text("name", kName, "missing"), {"resource", 0x01010025, Attr::reference, {}, 0x7f010001}}}}});
  parts.push_back({"activity", {text("name", kName, "Unused"), {"enabled", 0x0101000e, Attr::boolean, {}, 0}}});
  const auto xml = compile(guest);
  const auto result = nh::player_manifest(compile(player_template()), xml, {}, player, android::parse_manifest(xml), false);
  const auto doc = android::axml::parse(result);
  const auto* app = child(doc.root, "application");
  REQUIRE(app);
  REQUIRE(child(*app, "activity", "com.example.questgame.Splash"));
  CHECK_FALSE(child(*app, "activity-alias"));
  CHECK_FALSE(child(*app, "service"));
  const auto* engine = child(*app, "activity", "com.example.questgame.Engine");
  REQUIRE(engine);
  CHECK_FALSE(child(*engine, "intent-filter"));
  CHECK_FALSE(child(*engine, "meta-data", "missing"));
  REQUIRE(child(*engine, "meta-data", "android.app.lib_name"));
  REQUIRE(engine->attribute(0x01010010, "exported"));
  CHECK(engine->attribute(0x01010010, "exported")->data == 0);
  REQUIRE(engine->attribute(0x01010011, "process"));
  CHECK(android::axml::text(*engine->attribute(0x01010011, "process")) == ":game");
  REQUIRE(engine->attribute(0x0101001f, "configChanges"));
  CHECK(engine->attribute(0x0101001f, "configChanges")->data == 42);
  const auto* unused = child(*app, "activity", "com.example.questgame.Unused");
  REQUIRE(unused);
  REQUIRE(unused->attribute(0x0101000e, "enabled"));
  CHECK(unused->attribute(0x0101000e, "enabled")->data == 0);
}

TEST_CASE("Unity can stream arbitrary assets without importing game layers, profiles or the player's digest") {
  android::ApkEdit edit;
  edit.player = true;
  edit.bytes["assets/venture-play.sha256"] = std::vector<std::uint8_t>(32);
  CHECK_FALSE(android::kept_from_game("assets/maps/first.bundle", edit));
  edit.unity_streaming_assets = true;
  CHECK(android::kept_from_game("assets/maps/first.bundle", edit));
  CHECK(android::kept_from_game("assets/startup.json", edit));
  CHECK_FALSE(android::kept_from_game("assets/openxr/1/api_layers/implicit.d/another.json", edit));
  CHECK_FALSE(android::kept_from_game("assets/dexopt/baseline.prof", edit));
  CHECK_FALSE(android::kept_from_game("assets/venture-play.sha256", edit));
  CHECK_FALSE(android::kept_from_game("assets//file", edit));
  CHECK_FALSE(android::kept_from_game("assets/path/../file", edit));
  CHECK_FALSE(android::kept_from_game("assets/back\\slash", edit));
  CHECK_FALSE(android::kept_from_game("classes.dex", edit));
}

TEST_CASE("the player leaves absent, short and non-application resource packages to the original APK") {
  const auto apk = temp_file(".apk");
  const auto player = android::player_package("com.example.questgame");
  write_zip(apk, {{"AndroidManifest.xml", compile(quest_manifest())}});
  CHECK(android::player_resources(android::Archive(apk), player).empty());
  write_zip(apk, {{"resources.arsc", bytes_of("unknown")}});
  CHECK(android::player_resources(android::Archive(apk), player).empty());
  write_zip(apk, {{"resources.arsc", resources_for("com.example.library", 2)}});
  CHECK(android::player_resources(android::Archive(apk), player).empty());
  auto table = resources_for("example");
  table[14] = 12;
  table[15] = 0;
  write_zip(apk, {{"resources.arsc", table}});
  CHECK(android::player_resources(android::Archive(apk), player).empty());
  write_zip(apk, {{"resources.arsc", resources_for("com.example.questgame")}});
  CHECK_THROWS(android::player_resources(android::Archive(apk), "a." + std::string(126, 'a')));
  CHECK_THROWS(android::player_resources(android::Archive(apk), "a.invalid/path"));
  fs::remove(apk);
}

TEST_CASE("the player runs the original Android game from its signed file and keeps private components private") {
  const auto root = temp_file("-player");
  fs::create_directories(root);
  const auto launcher = root / "venture.apk", game = root / "game.apk", out = root / "player.apk";
  const auto bootstrap = dex_file({"Lorg/venture_emu/play/PlayerFactory;"});
  write_zip(launcher, {{"assets/player/AndroidManifest.xml", compile(player_template())},
                       {"assets/player/classes.dex", bootstrap},
                       {"assets/game/classes.dex", dex_file({"Lorg/venture_emu/game/PlatformInit;"})},
                       {"assets/game/lib/arm64-v8a/libopenxr_loader.so", bytes_of("loader")},
                       {"assets/game/lib/arm64-v8a/libventure_gles.so", bytes_of("gles")},
                       {"assets/quest_layer/libventure_quest_layer.so", bytes_of("core")},
                       {"assets/quest_layer/venture_quest_layer.json", bytes_of("{}")}});
  auto guest = quest_manifest();
  guest.attrs.push_back(text("versionName", 0x0101021c, "1.2.7"));
  guest.children[1].attrs.push_back(text("name", kName, ".MyGame"));
  guest.children[1].attrs.push_back({"theme", 0x01010000, Attr::reference, {}, 0x7f050000});
  guest.children[1].children[2].attrs.push_back({"theme", 0x01010000, Attr::reference, {}, 0x7f050001});
  guest.children[1].children.push_back({"meta-data", {text("name", kName, "app.title"),
      {"value", 0x01010024, Attr::reference, {}, 0x7f030001}}});
  guest.children[1].children[2].children.push_back({"meta-data", {text("name", kName, "level"),
      {"resource", 0x01010025, Attr::reference, {}, 0x7f010002}}});
  guest.children.push_back({"uses-permission", {text("name", kName, "android.permission.RECORD_AUDIO")}});
  guest.children.push_back({"uses-permission", {text("name", kName, "android.permission.REQUEST_INSTALL_PACKAGES")}});
  write_zip(game, {{"AndroidManifest.xml", compile(guest)}, {"classes.dex", dex_file({"Lcom/example/Main;"})},
                   {"resources.arsc", resources_for("com.example.questgame")},
                   {"res/raw/level.bin", bytes_of("level")},
                   {"res/raw/../ignored", bytes_of("ignored")},
                   {"lib/arm64-v8a/libopenxr_loader.so", bytes_of("old")},
                   {"lib/arm64-v8a/libmain.so", bytes_of("main")},
                   {"lib/armeabi-v7a/libmain.so", bytes_of("32")},
                   {"lib/arm64-v8a/nested/libignored.so", bytes_of("no")},
                   {"assets/bin/Data/boot.config", bytes_of("boot data")},
                   {"assets/bin/Data/Managed/Metadata/global-metadata.dat", bytes_of("metadata")},
                   {"assets/aa/Android/scene.bundle", bytes_of("level")},
                   {"assets/main.obb.png", bytes_of("embedded expansion"), true},
                   {"assets/bin/Data/../unrelated", bytes_of("ignored")},
                   {"assets/game-files", bytes_of("game assets")}});
  {
    std::ifstream original(game, std::ios::binary);
    const auto sha = digest::sha256(original);
    const auto player = android::player_package("com.example.questgame");
    auto plan = nh::plan(nh::profile(game), other_host());
    REQUIRE(plan.blockers.empty());
    auto edit = android::prepare_player(game, plan, launcher, root / "lib", player, sha);
    REQUIRE(edit.player);
    CHECK_THROWS(android::prepare_player(game, plan, launcher, root / "lib", player, "bad"));
    android::rewrite_apk(game, edit, out);
    std::ifstream after(game, std::ios::binary);
    CHECK(digest::sha256(after) == sha);
    const auto installed = android::read_apk(out);
    CHECK(installed.package == player);
    CHECK(installed.version_code == 7);
    CHECK(installed.version_name == "1.2.7");
    CHECK(installed.min_sdk == 30);
    CHECK(installed.target_sdk == 32);
    CHECK(has(installed.permissions, "android.permission.RECORD_AUDIO"));
    CHECK_FALSE(has(installed.permissions, "android.permission.REQUEST_INSTALL_PACKAGES"));
    REQUIRE_FALSE(installed.launch_filters.empty());
    CHECK(installed.launch_filters.front().activity == "com.unity3d.player.UnityPlayerActivity");
    android::Archive host(out);
    REQUIRE(host.find("resources.arsc"));
    auto expected = resources_for(player);
    const auto original_name = resources_for("com.example.questgame", 0);
    expected.insert(expected.end(), original_name.begin() + 12, original_name.end());
    expected[4] = 76;  // 12 + two 288-byte packages
    expected[5] = 2;
    expected[8] = 2;
    CHECK(host.read(*host.find("resources.arsc")) == expected);
    REQUIRE(host.find("res/raw/level.bin"));
    CHECK(host.read(*host.find("res/raw/level.bin")) == bytes_of("level"));
    CHECK_FALSE(host.find("res/raw/../ignored"));
    const auto doc = android::axml::parse(host.read(*host.find("AndroidManifest.xml")));
    const auto* app = child(doc.root, "application");
    REQUIRE(app);
    const auto* title = child(*app, "meta-data", "app.title");
    REQUIRE(title);
    REQUIRE(app->attribute(0x01010000, "theme"));
    CHECK(app->attribute(0x01010000, "theme")->data == 0x7f050000);
    const auto* value = title->attribute(0x01010024, "value");
    REQUIRE(value);
    CHECK(value->type == android::axml::kReference);
    CHECK(value->data == 0x7f030001);
    const auto* activity = child(*app, "activity");
    REQUIRE(activity);
    const auto* level = child(*activity, "meta-data", "level");
    REQUIRE(level);
    REQUIRE(activity->attribute(0x01010000, "theme"));
    CHECK(activity->attribute(0x01010000, "theme")->data == 0x7f050001);
    const auto* ref = level->attribute(0x01010025, "resource");
    REQUIRE(ref);
    CHECK(ref->type == android::axml::kReference);
    CHECK(ref->data == 0x7f010002);
    // Unity can stream its data by opening the installed APK as a ZIP.
    // The other assets still come from the verified game via ResourcesLoader.
    android::Archive game_files(game);
    for (const auto* entry : {"assets/bin/Data/boot.config", "assets/bin/Data/Managed/Metadata/global-metadata.dat",
                              "assets/aa/Android/scene.bundle", "assets/main.obb.png"}) {
      REQUIRE(host.find(entry));
      REQUIRE(game_files.find(entry));
      CHECK(host.read(*host.find(entry)) == game_files.read(*game_files.find(entry)));
    }
    CHECK_FALSE(host.find("assets/bin/Data/../unrelated"));
    CHECK_FALSE(host.find("assets/game-files"));
    CHECK_FALSE(host.find("lib/armeabi-v7a/libmain.so"));
    CHECK_FALSE(host.find("lib/arm64-v8a/nested/libignored.so"));
    REQUIRE(host.find("lib/arm64-v8a/libmain.so"));
    REQUIRE(host.find("lib/arm64-v8a/libopenxr_loader.so"));
    CHECK(host.read(*host.find("lib/arm64-v8a/libmain.so")) == bytes_of("main"));
    CHECK(host.read(*host.find("lib/arm64-v8a/libopenxr_loader.so")) == bytes_of("loader"));
    REQUIRE(host.find("classes.dex"));
    CHECK(host.read(*host.find("classes.dex")) == bootstrap);
    REQUIRE(host.find("assets/venture-play.sha256"));
    CHECK(host.read(*host.find("assets/venture-play.sha256")).size() == 32);
  }
  fs::remove_all(root);
}

TEST_CASE("a PICO game's packaged OpenXR manifest grants only the scene commands in its plan") {
  const auto venture_apk = temp_file("-venture.apk"), game = temp_file("-game.apk");
  const auto work = temp_file("-work");
  constexpr auto base = R"({"api_layer":{"instance_extensions":[{"name":"XR_FB_haptic_pcm","extension_version":"1"}]}})";
  write_zip(venture_apk, {{"assets/player/AndroidManifest.xml", compile(player_template())},
                          {"assets/player/classes.dex", dex_file({"Lorg/venture_emu/play/PlayerFactory;"})},
                          {"assets/game/classes.dex", dex_file({"Lorg/venture_emu/game/PlatformInit;"})},
                          {"assets/game/lib/arm64-v8a/libopenxr_loader.so", bytes_of("loader")},
                          {"assets/game/lib/arm64-v8a/libventure_gles.so", bytes_of("gles")},
                          {"assets/quest_layer/libventure_quest_layer.so", bytes_of("core")},
                          {"assets/quest_layer/venture_quest_layer.json", bytes_of(base)}});
  auto host = other_host();
  host.android_api = 34;
  host.xr_api_minor = 1;
  host.xr_permissions = {"com.picovr.permission.SPATIAL_DATA"};
  host.xr_extensions.insert({{"XR_EXT_future", 1}, {"XR_BD_spatial_sensing", 1}, {"XR_BD_spatial_scene", 1}});
  for (int mode : {0, 1, 2}) {
    auto manifest = quest_manifest();
    if (mode) manifest.children.push_back({"uses-permission", {text("name", kName, "com.oculus.permission.USE_SCENE")}});
    if (mode == 2) host.xr_extensions.emplace("XR_BD_spatial_mesh", 1);
    write_zip(game, {{"AndroidManifest.xml", compile(manifest)},
                     {"lib/arm64-v8a/libopenxr_loader.so", bytes_of("bundled loader")}});
    const auto plan = nh::plan(nh::profile(game), host);
    REQUIRE(plan.blockers.empty());
    const auto edit = android::adapt_game(game, plan, venture_apk, work);
    const auto& raw = edit.bytes.at("assets/openxr/1/api_layers/implicit.d/venture_quest_layer.json");
    const auto json = parse_json(std::string(raw.begin(), raw.end()));
    const auto& extensions = json.at("api_layer").at("instance_extensions");
    REQUIRE(extensions.size() == (mode == 0 ? 1 : mode == 1 ? 4 : 5));
    CHECK(extensions[0].at("name") == "XR_FB_haptic_pcm");
    for (const auto& extension : extensions) {
      const std::string name = extension.at("name");
      REQUIRE(has(plan.layer_extensions, name));
      REQUIRE(quest_xr::find(name));
      CHECK(extension.at("extension_version") == std::to_string(quest_xr::find(name)->version));
    }
    CHECK(has(android::parse_manifest(edit.bytes.at("AndroidManifest.xml")).permissions,
              "com.picovr.permission.SPATIAL_DATA") == (mode != 0));

    // The player has its own manifest. Scene access and OpenXR startup
    // must still follow the title and run in the game's process.
    std::ifstream source(game, std::ios::binary);
    const auto hosted = android::prepare_player(game, plan, venture_apk, work / "player",
                                               android::player_package("com.example.questgame"), digest::sha256(source));
    CHECK(hosted.bytes.at("assets/openxr/1/api_layers/implicit.d/venture_quest_layer.json") == raw);
    const auto& installed = hosted.bytes.at("AndroidManifest.xml");
    CHECK(has(android::parse_manifest(installed).permissions, "com.picovr.permission.SPATIAL_DATA") == (mode != 0));
    const auto doc = android::axml::parse(installed);
    const auto* app = child(doc.root, "application");
    REQUIRE(app);
    const auto* startup = child(*app, "provider", plan.platform_broker ? nh::kPlatformOpenXrProvider : nh::kOpenXrProvider);
    REQUIRE(startup);
    const auto* process = startup->attribute(0x01010011, "process");
    REQUIRE(process);
    CHECK(android::axml::text(*process) == ":game");
  }
  std::error_code ec;
  fs::remove(venture_apk, ec);
  fs::remove(game, ec);
  fs::remove_all(work, ec);
}

TEST_CASE("a game is adapted from the assets the Venture APK carries") {
  std::vector<std::string> taken{"classes.dex", "classes2.dex", "lib/x.so"};
  CHECK(android::next_dex_name(taken) == "classes3.dex");
  CHECK(android::next_dex_name(std::vector<std::string>{}) == "classes.dex");

  const std::string placeholder = "libventure_platform_alias_placeholder_soname_long_enough.so";
  const auto stub = elf64({}, "ovr_PlatformInitializeAndroid", placeholder);
  const auto alias = android::named_alias(stub, "libOVRPlatformRenamed.so");
  CHECK(android::elf::soname(alias) == "libOVRPlatformRenamed.so");
  CHECK(alias.size() == stub.size());
  CHECK_THROWS(android::named_alias(stub, placeholder + "x"));
  CHECK_THROWS(android::named_alias(stub, ""));

  const auto venture_apk = temp_file("-venture.apk"), game = temp_file("-game.apk");
  const auto work = temp_file("-work");
  write_zip(venture_apk, {{"assets/game/classes.dex", dex_file({"Lorg/venture_emu/game/PlatformInit;"})},
                          {"assets/game/lib/arm64-v8a/libvrapi.so", bytes_of("venture vrapi")},
                          {"assets/game/lib/arm64-v8a/libovrplatformloader.so", bytes_of("venture platform")},
                          {"assets/game/lib/arm64-v8a/libopenxr_loader.so", bytes_of("khronos loader")},
                          {"assets/game/lib/arm64-v8a/libventure_gles.so", bytes_of("venture gles")},
                          {"assets/game/lib/armeabi-v7a/libventure_gles.so", bytes_of("venture gles 32")},
                          {"assets/game/platform_alias.so", stub},
                          {"assets/game/lib/armeabi-v7a/libvrapi.so", bytes_of("venture vrapi 32")},
                          {"assets/game/lib/armeabi-v7a/libventure_legacy_abi.so", bytes_of("armv7 gnu support")},
                          {"assets/game/lib/armeabi-v7a/libovrplatformloader.so", bytes_of("venture platform 32")},
                          {"assets/game/lib/armeabi-v7a/libopenxr_loader.so", bytes_of("khronos loader 32")},
                          {"assets/game/lib/armeabi-v7a/platform_alias.so", stub},
                          {"assets/game/meta/com.oculus.os.dex", dex_file({"Lcom/oculus/os/AnalyticsEvent;"})},
                          {"assets/game/meta/horizonos.os.dex", dex_file({"Lhorizonos/os/Build;"})}});
  const std::string runtime_package = "com.oculus.systemactivities";
  const std::string suffix = '\0' + runtime_package + ".Foo" + '\0' + "prefix" + runtime_package + '\0' + runtime_package;
  const std::string player = runtime_package + suffix;
  write_zip(game, {{"AndroidManifest.xml", compile(quest_manifest())},
                   {"classes.dex", dex_file({"Lcom/example/Main;", "Lcom/oculus/os/AnalyticsEvent;"})},
                   {"lib/arm64-v8a/libunity.so", bytes_of(player)},
                   {"lib/armeabi-v7a/libunity.so", bytes_of(player)},
                   {"lib/arm64-v8a/libvrapi.so", bytes_of("meta vrapi")}});
  nh::Plan plan;
  plan.abi = "arm64-v8a";
  plan.replace = {{"libvrapi.so", nh::Supply::vrapi}, {"libOVRPlatformRenamed.so", nh::Supply::platform_alias}};
  plan.meta_java = true;
  plan.platform_broker = true;
  const auto edit = android::adapt_game(game, plan, venture_apk, work);
  REQUIRE(edit.files.contains("lib/arm64-v8a/libvrapi.so"));
  auto provider = std::string(nh::kVenturePackage);
  provider.resize(runtime_package.size(), '\0');
  REQUIRE(edit.bytes.contains("lib/arm64-v8a/libunity.so"));
  CHECK(edit.bytes.at("lib/arm64-v8a/libunity.so") == bytes_of(provider + suffix));
  CHECK_FALSE(edit.bytes.contains("lib/armeabi-v7a/libunity.so"));
  auto untouched = plan;
  untouched.replace.clear();
  const auto platform_only = android::adapt_game(game, untouched, venture_apk, work);
  CHECK_FALSE(platform_only.bytes.contains("lib/arm64-v8a/libunity.so"));
  CHECK_FALSE(platform_only.files.contains("lib/arm64-v8a/libventure_gles.so"));
  REQUIRE(edit.files.contains("lib/arm64-v8a/libovrplatformloader.so"));
  REQUIRE(edit.files.contains("lib/arm64-v8a/libventure_gles.so"));
  REQUIRE(edit.bytes.contains("lib/arm64-v8a/libOVRPlatformRenamed.so"));
  CHECK(android::elf::soname(edit.bytes.at("lib/arm64-v8a/libOVRPlatformRenamed.so")) == "libOVRPlatformRenamed.so");
  // Venture's classes, and only the Meta package the game does not define.
  REQUIRE(edit.bytes.contains("classes2.dex"));
  CHECK(android::dex::classes(edit.bytes.at("classes2.dex")) ==
        std::vector<std::string>{"Lorg/venture_emu/game/PlatformInit;"});
  REQUIRE(edit.bytes.contains("classes3.dex"));
  CHECK(android::dex::classes(edit.bytes.at("classes3.dex")) == std::vector<std::string>{"Lhorizonos/os/Build;"});
  CHECK_FALSE(edit.bytes.contains("classes4.dex"));
  const auto doc = android::axml::parse(edit.bytes.at("AndroidManifest.xml"));
  CHECK(child(doc.root, "queries"));
  const auto* app = child(doc.root, "application");
  REQUIRE(app);
  CHECK(child(*app, "provider", nh::kPlatformXrProvider));

  // An ARM32 game gets the 32-bit libraries the APK carries, its own OpenXR
  // loader included; other ABIs have none.
  const auto contents = [](const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  plan.replace.push_back({"libopenxr_loader.so", nh::Supply::openxr_loader});
  const auto edit64 = android::adapt_game(game, plan, venture_apk, work);
  CHECK(contents(edit64.files.at("lib/arm64-v8a/libopenxr_loader.so")) == "khronos loader");
  auto arm32 = plan;
  arm32.abi = "armeabi-v7a";
  const auto edit32 = android::adapt_game(game, arm32, venture_apk, work);
  REQUIRE(edit32.files.contains("lib/armeabi-v7a/libvrapi.so"));
  CHECK(edit32.bytes.at("lib/armeabi-v7a/libunity.so") == bytes_of(provider + suffix));
  CHECK(contents(edit32.files.at("lib/armeabi-v7a/libvrapi.so")) == "venture vrapi 32");
  CHECK(contents(edit32.files.at("lib/armeabi-v7a/libventure_legacy_abi.so")) == "armv7 gnu support");
  CHECK_FALSE(edit.files.contains("lib/arm64-v8a/libventure_legacy_abi.so"));
  REQUIRE(edit32.files.contains("lib/armeabi-v7a/libovrplatformloader.so"));
  REQUIRE(edit32.files.contains("lib/armeabi-v7a/libventure_gles.so"));
  CHECK(contents(edit32.files.at("lib/armeabi-v7a/libventure_gles.so")) == "venture gles 32");
  CHECK_FALSE(edit32.files.contains("lib/arm64-v8a/libventure_gles.so"));
  CHECK(contents(edit32.files.at("lib/armeabi-v7a/libovrplatformloader.so")) == "venture platform 32");
  REQUIRE(edit32.files.contains("lib/armeabi-v7a/libopenxr_loader.so"));
  CHECK(contents(edit32.files.at("lib/armeabi-v7a/libopenxr_loader.so")) == "khronos loader 32");
  REQUIRE(edit32.bytes.contains("lib/armeabi-v7a/libOVRPlatformRenamed.so"));
  CHECK_FALSE(edit32.files.contains("lib/arm64-v8a/libvrapi.so"));
  auto x86 = plan;
  x86.abi = "x86_64";
  CHECK_THROWS(android::adapt_game(game, x86, venture_apk, work));
  std::error_code ec;
  fs::remove(venture_apk, ec);
  fs::remove(game, ec);
  fs::remove_all(work, ec);
}

TEST_CASE("a game's GLES context is made without KHR_no_error, which the headset's runtime cannot share") {
  using venture::gles::kNone;
  using venture::gles::without_no_error;
  using List = std::vector<std::int32_t>;
  List out;
  // The Walking Dead: Saints & Sinners' kind: version, priority and no error; only the last pair goes.
  const std::int32_t asked[]{0x3098, 3, 0x30FB, 2, 0x31B3, 1, 0x3100, 0x3102, kNone};
  CHECK(without_no_error(asked, out));
  CHECK(out == List{0x3098, 3, 0x30FB, 2, 0x3100, 0x3102, kNone});
  // A context without it is made as asked.
  const std::int32_t plain[]{0x3098, 3, kNone};
  CHECK_FALSE(without_no_error(plain, out));
  CHECK(out == List{0x3098, 3, kNone});
  CHECK_FALSE(without_no_error(nullptr, out));
  CHECK(out == List{kNone});
  // Pairs are read as pairs: a value that happens to be the attribute's code stays.
  const std::int32_t value_like[]{0x3100, 0x31B3, kNone};
  CHECK_FALSE(without_no_error(value_like, out));
  CHECK(out == List{0x3100, 0x31B3, kNone});
}

TEST_CASE("OpenXR discovery fills gaps in existing broker queries exactly once") {
  nh::Plan plan;
  plan.replace = {{"libopenxr_loader.so", nh::Supply::openxr_loader}};
  for (const auto& [existing, expected] : std::vector<std::pair<std::string, std::string_view>>{
           {std::string(nh::kRuntimeBroker), nh::kSystemRuntimeBroker},
           {"other;" + std::string(nh::kSystemRuntimeBroker), nh::kRuntimeBroker},
           {std::string(nh::kRuntimeBroker) + ".other", nh::kRuntimeBrokers}}) {
    auto manifest = quest_manifest();
    manifest.children.insert(manifest.children.begin(),
        Node{"queries", {}, {{"provider", {text("authorities", 0x01010018, existing)}}}});
    const auto adapted = nh::adapt_manifest(compile(manifest), plan);
    const auto doc = android::axml::parse(adapted);
    std::vector<std::string> authorities;
    for (const auto& node : doc.root.children)
      if (node.name == "queries")
        if (const auto* provider = child(node, "provider"))
          authorities.push_back(android::axml::text(*provider->attribute(0x01010018, "authorities")));
    CHECK(authorities == std::vector<std::string>{existing, std::string(expected)});
    CHECK(nh::adapt_manifest(adapted, plan) == android::axml::serialize(doc));
  }
}

TEST_CASE("a game whose OpenXR loader Venture supplies may reach the headset's runtime broker") {
  const auto original = compile(quest_manifest());
  nh::Plan plan;
  plan.replace = {{"libvrapi.so", nh::Supply::vrapi}};
  const auto adapted = nh::adapt_manifest(original, plan);
  const auto doc = android::axml::parse(adapted);
  CHECK(child(doc.root, "uses-permission", nh::kOpenXrPermission));
  CHECK(child(doc.root, "uses-permission", nh::kOpenXrSystemPermission));
  CHECK_FALSE(child(doc.root, "uses-permission", "android.permission.INTERNET"));
  const auto* queries = child(doc.root, "queries");
  REQUIRE(queries);
  const auto* provider = child(*queries, "provider");
  REQUIRE(provider);
  CHECK(android::axml::text(*provider->attribute(0x01010018, "authorities")) == nh::kRuntimeBrokers);
  CHECK(child(*queries, "package", nh::kVenturePackage));
  // The runtime's and the layers' packages stay visible to the game: a Monado-based runtime's client binds its
  // service. Each action once, as the Khronos loader's AAR declares them.
  for (const auto action : {nh::kRuntimeService, nh::kLayerService}) {
    const auto n = std::ranges::count_if(queries->children, [&](const android::axml::Node& c) {
      return !c.text && c.name == "intent" && child(c, "action", action);
    });
    CHECK(n == 1);
  }
  CHECK(nh::adapt_manifest(adapted, plan) == android::axml::serialize(android::axml::parse(adapted)));
  // A game that keeps its own loader and the Meta pieces gets nothing.
  CHECK(nh::adapt_manifest(original, nh::Plan{}) == android::axml::serialize(android::axml::parse(original)));
}

TEST_CASE("the system runtime manifest the loader falls back to names the library games must declare") {
  const auto root = temp_file("-root");
  const auto write = [&](const char* partition, std::string_view name, std::string_view json) {
    const auto dir = root / partition / "etc/openxr/1";
    fs::create_directories(dir);
    std::ofstream(dir / name) << json;
  };
  CHECK(nh::system_runtime_library("arm64-v8a", root).empty());
  write("system", "active_runtime.json",
        R"({"file_format_version": "1.0.0", "runtime": {"library_path": "/system/lib64/libopenxr.google.so"}})");
  CHECK(nh::system_runtime_library("arm64-v8a", root) == "libopenxr.google.so");
  // In each place the loader tries the manifest for its ABI first.
  write("system", "active_runtime.arm64-v8a.json", R"({"runtime": {"library_path": "libxr64.so"}})");
  CHECK(nh::system_runtime_library("arm64-v8a", root) == "libxr64.so");
  CHECK(nh::system_runtime_library("armeabi-v7a", root) == "libopenxr.google.so");
  // It looks in /product before /system, and stops at the first manifest it
  // finds even when that one names no library.
  write("product", "active_runtime.json", R"({"runtime": {"library_path": "libvendor_xr.so"}})");
  CHECK(nh::system_runtime_library("arm64-v8a", root) == "libvendor_xr.so");
  write("product", "active_runtime.json", "{}");
  CHECK(nh::system_runtime_library("arm64-v8a", root).empty());
  fs::remove_all(root);
}

TEST_CASE("a 32-bit game on a device with both ABIs declares the runtime library its own ABI's manifest names") {
  // A device that runs ARM32 games natively and has a runtime manifest for
  // each ABI, naming different libraries (a Pico, for one).
  const auto root = temp_file("-root");
  const auto write = [&](std::string_view name, std::string_view library) {
    const auto dir = root / "system/etc/openxr/1";
    fs::create_directories(dir);
    std::ofstream(dir / name) << R"({"runtime": {"library_path": "/system/lib/)" << library << R"("}})";
  };
  write("active_runtime.arm64-v8a.json", "libxr64.so");
  write("active_runtime.armeabi-v7a.json", "libxr32.so");
  auto host = other_host();
  host.abis = {"arm64-v8a", "armeabi-v7a"};
  host.xr_system_libraries = nh::system_runtime_libraries(host.abis, root);
  CHECK(host.xr_system_libraries ==
        std::map<std::string, std::string>{{"arm64-v8a", "libxr64.so"}, {"armeabi-v7a", "libxr32.so"}});
  fs::remove_all(root);

  auto apk = nh::profile(android::parse_manifest(compile(quest_manifest())), quest_entries());
  apk.native_libraries.clear();
  // An ARM32-only title runs natively and gets the 32-bit runtime's library, not the 64-bit one.
  apk.slices = {{"armeabi-v7a", {"libmain.so", "libopenxr_loader.so"}}};
  auto plan = nh::plan(apk, host);
  CHECK(plan.execution == nh::Execution::native);
  CHECK(plan.abi == "armeabi-v7a");
  CHECK(plan.native_libraries == std::vector<std::string>{"libxr32.so"});
  // A game that ships both runs as 64-bit and gets the 64-bit one.
  apk.slices = {{"arm64-v8a", {"libmain.so", "libopenxr_loader.so"}}, {"armeabi-v7a", {"libmain.so", "libopenxr_loader.so"}}};
  plan = nh::plan(apk, host);
  CHECK(plan.abi == "arm64-v8a");
  CHECK(plan.native_libraries == std::vector<std::string>{"libxr64.so"});
  // On a CPU without AArch32 the same ARM32-only title is translated, and no
  // manifest names a 32-bit runtime there: nothing is declared.
  host.abis = {"arm64-v8a"};
  host.xr_system_libraries = {{"arm64-v8a", "libxr64.so"}};
  apk.slices = {{"armeabi-v7a", {"libmain.so", "libopenxr_loader.so"}}};
  plan = nh::plan(apk, host);
  CHECK(plan.execution == nh::Execution::translated_a32);
  CHECK(plan.native_libraries.empty());
}

TEST_CASE("an OpenXR game declares the device's system runtime library so its loader may open it") {
  auto apk = nh::profile(android::parse_manifest(compile(quest_manifest())), quest_entries());
  auto host = other_host();
  // A runtime found through a broker needs nothing; a game that declares the library already keeps it.
  CHECK(nh::plan(apk, host).native_libraries.empty());
  host.xr_system_libraries = {{"arm64-v8a", "libopenxr.google.so"}};
  CHECK(nh::plan(apk, host).native_libraries.empty());
  auto pico = host;
  pico.pico = true;
  pico.android_api = 34;
  pico.xr_system_libraries["arm64-v8a"] = "libopenxr_forwardloader.so";
  auto declared = apk;
  declared.native_libraries.push_back("libopenxr_forwardloader.so");
  const auto player_plan = nh::plan(declared, pico);
  CHECK(player_plan.native_libraries == std::vector<std::string>{"libopenxr_forwardloader.so"});
  auto original = quest_manifest();
  original.children[1].children.push_back({"uses-native-library", {text("name", kName, "libopenxr_forwardloader.so")}});
  auto xml = compile(original);
  const auto player = nh::player_manifest(compile(player_template()), xml, player_plan,
      android::player_package(apk.package), android::parse_manifest(xml), false);
  CHECK(android::parse_manifest(player).native_libraries == std::vector<std::string>{"libopenxr_forwardloader.so"});
  apk.native_libraries.clear();
  const auto plan = nh::plan(apk, host);
  CHECK(plan.native_libraries == std::vector<std::string>{"libopenxr.google.so"});

  const Node activity{"activity", {text("name", kName, ".Game")}, {filter({kMain}, {kLauncher})}};
  const Node bare{"manifest", {text("package", 0, "com.example.game")}, {{"application", {}, {activity}}}};
  const auto adapted = nh::adapt_manifest(compile(bare), plan);
  const auto doc = android::axml::parse(adapted);
  const auto* app = child(doc.root, "application");
  REQUIRE(app);
  const auto* library = child(*app, "uses-native-library", "libopenxr.google.so");
  REQUIRE(library);
  const auto* required = library->attribute(0x0101028e, "required");
  REQUIRE(required);
  CHECK(required->type == android::axml::kBoolean);
  CHECK(required->data == 0);
  CHECK(android::parse_manifest(adapted).native_libraries == std::vector<std::string>{"libopenxr.google.so"});
  // Adapting again adds nothing.
  CHECK(nh::adapt_manifest(adapted, plan) == android::axml::serialize(android::axml::parse(adapted)));

  // A game with no OpenXR or VrApi library opens no runtime.
  apk.slices = {{"arm64-v8a", {"libmain.so"}}};
  CHECK(nh::plan(apk, host).native_libraries.empty());
}

TEST_CASE("a game on another headset gets only approved OpenXR layers beside Venture's") {
  auto apk = nh::profile(android::parse_manifest(compile(quest_manifest())), quest_entries());
  auto host = other_host();
  host.layer_providers = {{"org.example.layers", "1.2", 7, "/data/app/org.example.layers/base.apk"}};
  CHECK(nh::plan(apk, host).layer_providers.empty());
  host.approved_layers.insert(host.layer_providers.front().key());
  host.layer_providers.push_back({"org.example.other", "1", 5, "/data/app/other/base.apk"});
  const auto plan = nh::plan(apk, host);
  CHECK(plan.takes_layers);
  REQUIRE(plan.layer_providers.size() == 1);
  CHECK(plan.layer_providers[0].package == "org.example.layers");
  auto changed = host;
  ++changed.layer_providers[0].updated;
  CHECK(nh::plan(apk, changed).layer_providers.empty());
  changed = host;
  changed.approved_layers.clear();
  CHECK(nh::plan(apk, changed).layer_providers.empty());
  // Keep tracking the game's layer stamp even when no app is enabled.
  CHECK(nh::plan(apk, other_host()).takes_layers);
  // A Meta headset runs the game as it is, and a game without OpenXR or VrApi opens no layer.
  auto meta = meta_host();
  meta.layer_providers = host.layer_providers;
  meta.approved_layers = host.approved_layers;
  CHECK_FALSE(nh::plan(apk, meta).takes_layers);
  CHECK(nh::plan(apk, meta).layer_providers.empty());
  apk.slices = {{"arm64-v8a", {"libmain.so"}}};
  CHECK_FALSE(nh::plan(apk, host).takes_layers);
  CHECK(nh::plan(apk, host).layer_providers.empty());

  // The adapter copies each implicit layer's manifest and the library it names for the game's ABI.
  const auto venture_apk = temp_file("-venture.apk"), game = temp_file("-game.apk"), offered = temp_file("-layers.apk");
  const auto work = temp_file("-work");
  write_zip(venture_apk, {{"assets/game/classes.dex", dex_file({"Lorg/venture_emu/game/PlatformInit;"})}});
  write_zip(game, {{"AndroidManifest.xml", compile(quest_manifest())},
                   {"lib/arm64-v8a/libtaken_layer.so", bytes_of("the game's own")}});
  const std::string layer = R"({"file_format_version": "1.0.0", "api_layer": {"name": "XR_APILAYER_EXAMPLE_pads",
    "library_path": "libpads_layer.so", "api_version": "1.1", "implementation_version": "1",
    "description": "pads", "disable_environment": "DISABLE_XR_APILAYER_EXAMPLE_pads"}})";
  const std::string dir = std::string(nh::kImplicitLayers);
  write_zip(offered, {// A manifest that is not JSON skips only itself.
                      {dir + "broken.json", bytes_of("{")},
                      {dir + "pads.json", bytes_of(layer)},
                      // The loader lists only the folder's own manifests.
                      {dir + "more/pads2.json", bytes_of(R"({"api_layer": {"library_path": "libpads2.so"}})")},
                      {"lib/arm64-v8a/libpads2.so", bytes_of("pads2 64")},
                      {"lib/arm64-v8a/libpads_layer.so", bytes_of("pads 64")},
                      {"lib/armeabi-v7a/libpads_layer.so", bytes_of("pads 32")},
                      // A path instead of a file name, a library the game already has, none for this ABI.
                      {dir + "path.json", bytes_of(R"({"api_layer": {"library_path": "lib/libpath.so"}})")},
                      {dir + "taken.json", bytes_of(R"({"api_layer": {"library_path": "libtaken_layer.so"}})")},
                      {dir + "missing.json", bytes_of(R"({"api_layer": {"library_path": "libmissing.so"}})")}});
  nh::Plan adapt;
  adapt.abi = "arm64-v8a";
  // An app uninstalled since the headset check is skipped.
  adapt.layer_providers = {{"org.example.gone", "1", 1, temp_file("-gone.apk")},
                           {"org.example.layers", "1.2", 7, offered}};
  const auto edit = android::adapt_game(game, adapt, venture_apk, work);
  REQUIRE(edit.bytes.contains(dir + "pads.json"));
  CHECK(edit.bytes.at(dir + "pads.json") == bytes_of(layer));
  REQUIRE(edit.bytes.contains("lib/arm64-v8a/libpads_layer.so"));
  CHECK(edit.bytes.at("lib/arm64-v8a/libpads_layer.so") == bytes_of("pads 64"));
  for (const auto* skipped : {"path", "taken", "missing"}) CHECK_FALSE(edit.bytes.contains(dir + skipped + ".json"));
  CHECK_FALSE(edit.bytes.contains("lib/arm64-v8a/libtaken_layer.so"));
  CHECK_FALSE(edit.bytes.contains(dir + "broken.json"));
  CHECK_FALSE(edit.bytes.contains(dir + "pads2.json"));
  CHECK_FALSE(edit.bytes.contains(dir + "more/pads2.json"));
  CHECK_FALSE(edit.bytes.contains("lib/arm64-v8a/libpads2.so"));
  std::error_code ec;
  for (const auto& file : {venture_apk, game, offered}) fs::remove(file, ec);
  fs::remove_all(work, ec);
}
