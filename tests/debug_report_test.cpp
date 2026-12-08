// SPDX-License-Identifier: GPL-3.0-or-later
#include "launcher/debug_report.h"
#include "launcher/diagnosis.h"
#include "common/process.h"
#include "common/library/library.h"
#include <doctest/doctest.h>
#include <chrono>
#include <format>
#include <fstream>

using namespace venture;
using namespace venture::launcher;

TEST_CASE("debug report: known causes, most specific first") {
  CHECK_FALSE(diagnose("all fine\n").has_value());
  auto xr = diagnose("  1.0 1 E [runtime] Your configured OpenXR runtime is unavailable. Make sure ...\n");
  REQUIRE(xr);
  CHECK(xr->cause.find("No OpenXR runtime") != std::string::npos);
  // A crash after the game could not read its account: the account is the cause.
  // SteamVR saw no headset (Animal Company report): that, not a closing runtime, is the cause.
  auto no_hmd = diagnose("E [runtime] The OpenXR runtime failed to create an instance (XrResult -2). Close ...\n"
                         "[Info] - No connected devices found. Returning best error "
                         "VRInitError_Driver_WirelessHmdNotConnectedAndNoSteam\n");
  REQUIRE(no_hmd);
  CHECK(no_hmd->cause.find("found no headset") != std::string::npos);
  // An implicit OpenXR layer whose DLL does not load failed the instance (Haymaker
  // report, Venture 0.2.4): the report's own check of the layers names it.
  constexpr std::string_view loader_failure =
      "Error [GENERAL | xrCreateInstance | OpenXR-Loader] : Failed loading layer information\n"
      "E [runtime] The OpenXR runtime could not create an instance (XrResult -32)\n";
  auto layer = diagnose(std::string(loader_failure) +
                        "OpenXR API layer broken: XR_APILAYER_reshade (C:\\ProgramData\\ReShade\\ReShade64_XR.json): "
                        "the library C:\\ProgramData\\ReShade\\ReShade64.dll is a x86 DLL, not one for this x64 "
                        "process\n");
  REQUIRE(layer);
  CHECK(layer->cause.find("OpenXR API layer") != std::string::npos);
  CHECK(layer->cause.find("Broken layer: XR_APILAYER_reshade (C:\\ProgramData\\ReShade\\ReShade64_XR.json): the "
                          "library") != std::string::npos);
  CHECK(layer->advice.find("uninstall") != std::string::npos);
  // This Venture's own line, after it left the layer out and still failed.
  auto runtime_named = diagnose(std::string(loader_failure) +
                                "W [xr] OpenXR API layer broken: XR_APILAYER_x (x.json): its library x.dll "
                                "does not load (Windows error 126: The specified module could not be found.)\n");
  REQUIRE(runtime_named);
  CHECK(runtime_named->cause.find("Broken layer: XR_APILAYER_x (x.json): its library x.dll does not load (Windows "
                                  "error 126: The specified module could not be found.)") != std::string::npos);
  // A run that started after leaving the layer out is not failed by it.
  CHECK_FALSE(diagnose("Error [GENERAL | xrCreateInstance | OpenXR-Loader] : Failed loading layer information\n"
                       "I [xr] Host xrCreateInstance result=0\n")
                  .has_value());
  // A forced close from outside (H3VR2 report): on Virtual Desktop's runtime, name it and the SteamVR switch.
  constexpr std::string_view killed =
      "E [runtime] The app process ended with status 0xFFFFFFFF outside Venture's exit paths (another program, a "
      "host library or the Java runtime ended it)\n";
  auto vdxr = diagnose(std::string(killed) +
                       "I [facts] Host runtime: VirtualDesktopXR 1.1.0; headset: Meta Quest Pro (vendor 0xffffd23e)\n");
  REQUIRE(vdxr);
  CHECK(vdxr->cause.find("VDXR") != std::string::npos);
  CHECK(vdxr->advice.find("OpenXR Runtime to SteamVR") != std::string::npos);
  auto outside = diagnose(std::string(killed) + "I [facts] Host runtime: SteamVR/OpenXR 2.15.4; headset: Index\n");
  REQUIRE(outside);
  CHECK(outside->cause.find("Another program closed the game") != std::string::npos);
  auto vault = diagnose("W [ovrplatform] Meta session load failed stage=vault-session\nE [libc] Fatal signal 11\n");
  REQUIRE(vault);
  CHECK(vault->cause.find("Meta sign-in") != std::string::npos);
  auto lost = diagnose("E [vulkan-fault] Native Vulkan device lost on guest tid 7; ending the app\n");
  REQUIRE(lost);
  CHECK(lost->cause.find("graphics device") != std::string::npos);
  // A GLES game's loss, through ANGLE (Tales from the Galaxy's Edge's report said "no known failure signature").
  auto gles = diagnose("E [gfx] ANGLE: GL_CONTEXT_LOST (GL call); the GPU device was lost, ending the app as a fatal "
                       "error\n");
  REQUIRE(gles.has_value());
  CHECK(gles->device_lost);
  auto reset = diagnose("kernel: amdgpu 0000:03:00.0: amdgpu: GPU reset begin!\n");
  REQUIRE(reset);
  CHECK(reset->cause.find("reset the GPU") != std::string::npos);
  // GPU breadcrumbs: the cause quotes the verdict; one inside Venture's own pass is Venture's to fix, even with
  // the reset Windows logs for every device loss.
  constexpr std::string_view venture_verdict =
      "W [vulkan-fault] GPU fault verdict: the GPU stopped inside Venture's ASTC 8x8 texture decode of a 2048x2048 "
      "linear image (mip 0 at 2048x2048, layer 0) (submission 135, command buffer 1 of 2 (0x1234))\n";
  auto pass = diagnose(std::string(venture_verdict) + "E [vulkan-fault] Native Vulkan device lost on guest tid 7\n"
                       "Display 4101: Display driver amdkmdag stopped responding and has successfully recovered.\n");
  REQUIRE(pass);
  CHECK(pass->cause.find("Venture's own GPU work") != std::string::npos);
  CHECK(pass->cause.find("The GPU stopped inside Venture's ASTC 8x8 texture decode of a 2048x2048 linear image") !=
        std::string::npos);
  CHECK(pass->advice.find("Send this report") != std::string::npos);
  auto game = diagnose("W [vulkan-fault] GPU fault verdict: the GPU stopped in the game's commands (it holds no "
                       "Venture pass) (submission 9, command buffer 1 of 1 (0x10))\n"
                       "E [vulkan-fault] Native Vulkan device lost on guest tid 7\n");
  REQUIRE(game);
  CHECK(game->cause.find("The game lost the graphics device. The GPU stopped in the game's commands") !=
        std::string::npos);
  auto trap = diagnose("E [hle] unimplemented libandroid.so!AFoo\nE [libc] Fatal signal 11\n");
  REQUIRE(trap);
  CHECK(trap->cause.find("Android function") != std::string::npos);
  // A crash after the VR session was not created: the session is the cause.
  auto session = diagnose("E [xr] The VR session could not be created: Oculus refused it (XR_ERROR_GRAPHICS_DEVICE_"
                          "INVALID)\nE [libc] Fatal signal 6\n");
  REQUIRE(session);
  CHECK(session->cause.find("VR session") != std::string::npos);
  // An uncaught Java exception closed the app (Pinball FX VR's ProfileInstaller).
  auto java = diagnose("W [vfs] Missing expansion file: the game looked for patch.com.example.obb, which this "
                       "install does not have\nE [AndroidRuntime] FATAL EXCEPTION: pool-3-thread-1: "
                       "java.lang.NoClassDefFoundError: android/content/pm/PackageManager$PackageInfoFlags\n");
  REQUIRE(java);
  CHECK(java->cause.find("uncaught Java exception") != std::string::npos);
  CHECK(java->advice.find("fix in Venture") != std::string::npos);
  // The same on the game's Android main thread (Ballrs, while Unity starts).
  auto main_thread = diagnose("E [java] The game's Android main thread stopped on an uncaught "
                              "java.lang.NoClassDefFoundError: android/hardware/camera2/CameraManager$Availability"
                              "Callback\n");
  REQUIRE(main_thread);
  CHECK(main_thread->cause.find("uncaught Java exception") != std::string::npos);
  // Another game thread's exception that ended the app (RDR's Play Games shortcuts thread).
  auto other_thread = diagnose("E [runtime] The game stopped on an uncaught exception on its initialize-shortcuts "
                               "thread: java.lang.NoClassDefFoundError: android/content/pm/ShortcutManager\n");
  REQUIRE(other_thread);
  CHECK(other_thread->cause.find("uncaught Java exception") != std::string::npos);
  // UE4 and Unity probe for optional patch OBBs at every start: the probe alone
  // names no cause (Pinball FX VR quit for another reason and was told to reinstall).
  CHECK_FALSE(diagnose("W [vfs] Missing expansion file: the game looked for patch.com.example.obb, which this "
                       "install does not have\nI [Process] Application requested process exit 0\n").has_value());
  CHECK(diagnose("The Venture launcher needs a Wayland session, and no Wayland display was reachable")->cause.find(
            "Wayland") != std::string::npos);
  // A report: three starts in SteamOS's game mode failed, then one from the desktop
  // ran the game; its report blamed the missing Wayland session.
  const std::string failed_start =
      "331.249 31904 I [launcher] Venture native launcher starting.\n"
      "331.265 31904 E [launcher] Startup failed: The Venture launcher needs a Wayland session, and no Wayland "
      "display was reachable (check WAYLAND_DISPLAY and XDG_RUNTIME_DIR). (wayland not available)\n"
      "331.265 31904 E [launcher] Exit {\"children\":[],\"launcherExitCode\":1,\"reason\":\"launcher_exception\","
      "\"signal\":0}\n"
      "331.265 31904 E [launcher] Launcher initialization failed. See system graphics configuration and folder "
      "permissions.\n";
  const std::string good_start =
      "491.230 42784 I [launcher] Venture native launcher starting.\n"
      "491.473 42784 I [library] Found 0 complete installations.\n"
      "608.012 42784 I [launcher] Exit {\"children\":[],\"launcherExitCode\":0,\"reason\":\"window_close\","
      "\"signal\":0}\n";
  const auto recovered = without_recovered_startup_failures(failed_start + failed_start + good_start);
  CHECK(recovered.find("Startup failed") == std::string::npos);
  CHECK(recovered.find("launcher_exception") == std::string::npos);
  CHECK(recovered.find("Found 0 complete installations") != std::string::npos);
  CHECK_FALSE(diagnose(recovered).has_value());
  // A failure after the last good start, or with no good start, still counts.
  CHECK(diagnose(without_recovered_startup_failures(good_start + failed_start)).has_value());
  CHECK(diagnose(without_recovered_startup_failures(failed_start)).has_value());
  // A tail that begins inside a failed start.
  CHECK_FALSE(diagnose(without_recovered_startup_failures(failed_start.substr(failed_start.find('\n') + 1) +
                                                          good_start))
                  .has_value());
  CHECK(error_line("Something FAILED here"));
  CHECK(error_line("connection timed out"));
  CHECK_FALSE(error_line("errorless profile, xidle"));
  CHECK(noisy_line("Failed to parse bindings for ViveController"));
}

TEST_CASE("debug report: a failed run, its times, cause and next steps come first") {
  const auto data = fs::temp_directory_path() / ("venture-report-run-" + std::to_string(current_process_id()));
  fs::remove_all(data);
  fs::create_directories(data / "logs");
  const auto start = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()) - std::chrono::minutes(2);
  std::ofstream(data / "logs" / "runtime-com.example.game.log", std::ios::binary)
      << std::format("  1.000 1 I [launch] Process started at {:%FT%TZ}\n"
                     "  1.100 2 I [launch] Process started at {:%FT%TZ}\n"
                     "  2.000 2 W [ovrplatform] Meta session load failed stage=vault-session\n"
                     "  3.000 2 E [libc] Fatal signal 11 (SIGSEGV), code 1 in tid 2\n"
                     "  3.100 1 I [launch] Exit code: 139\n",
                     start, start + std::chrono::seconds(1));
  auto file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game",
                                  .game = "Example", .private_text = {"PrivateAlias"}});
  std::ifstream in(file, std::ios::binary);
  std::string text{std::istreambuf_iterator<char>(in), {}};
  CHECK(text.find("Game: Example (com.example.game)") != std::string::npos);
  CHECK(text.find("Last run: ") != std::string::npos);
  CHECK(text.find("start estimated") == std::string::npos);
  CHECK(text.find("Result: The runtime stopped unexpectedly (exit code 139).") != std::string::npos);
  CHECK(text.find("=== Likely cause ===\nThe game could not read your Meta sign-in.") != std::string::npos);
  CHECK(text.find("=== Next steps ===\n- Make sure your desktop keyring") != std::string::npos);
  CHECK(text.find("=== Errors logged during the last run") != std::string::npos);
  // The summary comes before the system details.
  CHECK(text.find("=== Likely cause ===") < text.find("=== System ==="));
  in.close();

  // launcher.log also holds earlier runs: an earlier run's runtime failure is not
  // this run's cause when the run's own log names one (Ballrs).
  std::ofstream(data / "logs" / "launcher.log", std::ios::binary)
      << "  0.500 9 W [launcher] Example stopped: The OpenXR runtime failed to create an instance (XrResult -2).\n";
  std::ofstream(data / "logs" / "runtime-com.example.game.log", std::ios::binary)
      << std::format("  1.000 1 I [launch] Process started at {:%FT%TZ}\n"
                     "  3.000 2 E [libc] Fatal signal 11 (SIGSEGV), code 1 in tid 2\n"
                     "  3.100 1 I [launch] Exit code: 139\n",
                     start);
  file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
  in.open(file, std::ios::binary);
  text.assign(std::istreambuf_iterator<char>(in), {});
  CHECK(text.find("=== Likely cause ===\nThe game crashed.") != std::string::npos);
  in.close();
  fs::remove(data / "logs" / "launcher.log");

  // A guest crash with no exit code logged (the process ended in Unity's crash handler)
  // is a failed run, not "did not fail" (Trombone Champ).
  std::ofstream(data / "logs" / "runtime-com.example.game.log", std::ios::binary)
      << std::format("  1.000 1 I [launch] Process started at {:%FT%TZ}\n"
                     "  3.000 2 E [signal] guest tid 1000 signal 11 code 1 at PC 0x1000, fault 0x14c\n"
                     "  3.010 2 E [CRASH] signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr --------\n",
                     start);
  file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
  in.open(file, std::ios::binary);
  text.assign(std::istreambuf_iterator<char>(in), {});
  CHECK(text.find("Result: The runtime stopped unexpectedly (exit code 139).") != std::string::npos);
  CHECK(text.find("The last run did not fail.") == std::string::npos);
  in.close();

  // A run stopped from Venture is not a failure.
  std::ofstream(data / "logs" / "runtime-com.example.game.log", std::ios::binary)
      << std::format("  1.000 1 I [launch] Process started at {:%FT%TZ}\n  9.000 1 I [launch] Exit code: 0 (stop "
                     "requested)\n",
                     start);
  file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
  in.open(file, std::ios::binary);
  text.assign(std::istreambuf_iterator<char>(in), {});
  CHECK(text.find("Result: stopped from Venture (exit code 0)") != std::string::npos);
  CHECK(text.find("The last run did not fail.") != std::string::npos);
  in.close();

  // A game that got no Meta user waits for one (Pinball FX VR's black screen): the report says to sign in.
  std::ofstream(data / "logs" / "runtime-com.example.game.log", std::ios::binary)
      << std::format("  1.000 1 I [launch] Process started at {:%FT%TZ}\n"
                     "  2.000 1 W [accounts] Application credentials received without a user: error -20001 "
                     "(-20001 means no Meta account is signed in for this game)\n"
                     "  9.000 1 I [launch] Exit code: 0 (stop requested)\n",
                     start);
  file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
  in.open(file, std::ios::binary);
  text.assign(std::istreambuf_iterator<char>(in), {});
  CHECK(text.find("=== Likely cause ===\nThe game ran without a Meta user") != std::string::npos);
  CHECK(text.find("- Sign in with Meta in Venture") != std::string::npos);
  in.close();

  // A game that closed on its failed ownership check: the sign-in is the cause, not another
  // game's crash in launcher.log (I Am Cat was told Table Troopers' Java exception).
  std::ofstream(data / "logs" / "launcher.log", std::ios::binary)
      << "  0.500 9 W [launcher] com.other.game stopped: The game's Android main thread stopped on an uncaught "
         "java.lang.NoClassDefFoundError: android/hardware/camera2/CameraManager$AvailabilityCallback\n";
  std::ofstream(data / "logs" / "runtime-com.example.game.log", std::ios::binary)
      << std::format("  1.000 1 I [launch] Process started at {:%FT%TZ}\n"
                     "  2.000 1 W [accounts] Application credentials received without a user: error -20001 "
                     "(-20001 means no Meta account is signed in for this game)\n"
                     "  2.100 1 W [ovrplatform] ovr_Entitlement_GetIsViewerEntitled request=1 type=0x1 error=-20001\n"
                     "  4.000 1 I [launch] Exit code: 0\n",
                     start);
  file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
  in.open(file, std::ios::binary);
  text.assign(std::istreambuf_iterator<char>(in), {});
  CHECK(text.find("Result: closed: it needs a signed-in Meta account that owns it") != std::string::npos);
  CHECK(text.find("=== Likely cause ===\nNo Meta account was signed in for the game") != std::string::npos);
  CHECK(text.find("- Sign in with Meta in Venture") != std::string::npos);
  in.close();

  // Another game's stop line in launcher.log names no cause for this run.
  std::ofstream(data / "logs" / "runtime-com.example.game.log", std::ios::binary)
      << std::format("  1.000 1 I [launch] Process started at {:%FT%TZ}\n  3.100 1 I [launch] Exit code: 139\n",
                     start);
  file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
  in.open(file, std::ios::binary);
  text.assign(std::istreambuf_iterator<char>(in), {});
  CHECK(text.find("uncaught Java exception") == std::string::npos);
  in.close();
  fs::remove_all(data);
}

TEST_CASE("debug report: modules injected into the game, and the first step after a device loss") {
  const auto data = fs::temp_directory_path() / ("venture-report-modules-" + std::to_string(current_process_id()));
  fs::remove_all(data);
  fs::create_directories(data / "logs");
  const auto start = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()) - std::chrono::minutes(2);
  auto report = [&](const std::string &log) {
    std::ofstream(data / "logs" / "runtime-com.example.game.log", std::ios::binary)
        << std::format("  1.000 1 I [launch] Process started at {:%FT%TZ}\n", start) << log;
    auto file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
    std::ifstream in(file, std::ios::binary);
    return std::string{std::istreambuf_iterator<char>(in), {}};
  };
  // H3VR2 on an AMD GPU with Medal running: the device loss names Medal first.
  const std::string medal =
      "  2.000 1 I [modules] Injected modules: none\n"
      "  9.000 3 I [modules] Injected module: C:\\Users\\u\\AppData\\Local\\Medal\\MedalHook_x64.dll (product "
      "\"Medal\", company \"Medal B.V.\", version \"4.2.0.0\")\n"
      "  9.000 3 W [modules] Injected modules: Medal\n";
  const std::string lost =
      "  537.696 3 E [vulkan-fault] Native Vulkan device lost on guest tid 1024; ending the app as a fatal error\n"
      "  537.800 1 I [launch] Exit code: 1\n";
  auto text = report(medal + lost);
  CHECK(text.find("Result: The runtime stopped unexpectedly (exit code 1). A capture or overlay program (Medal) was "
                  "loaded into the game. Close it fully, then try again. Last error: Native Vulkan device lost") !=
        std::string::npos);
  CHECK(text.find("=== Likely cause ===\nThe game lost the graphics device.") != std::string::npos);
  CHECK(text.find("=== Next steps ===\n- A capture or overlay program (Medal) was loaded into the game. Close it "
                  "fully, then try again.\n- Update the graphics driver") != std::string::npos);
  CHECK(text.find("=== Injected modules ===\nAt the last check: Medal\nC:\\Users\\u\\AppData\\Local\\Medal\\"
                  "MedalHook_x64.dll (product \"Medal\", company \"Medal B.V.\", version \"4.2.0.0\")\n") !=
        std::string::npos);

  // Without injected modules the device loss keeps its usual step, and the section says none.
  text = report("  2.000 1 I [modules] Injected modules: none\n" + lost);
  CHECK(text.find("=== Next steps ===\n- Update the graphics driver") != std::string::npos);
  CHECK(text.find("capture or overlay program") == std::string::npos);
  CHECK(text.find("=== Injected modules ===\nNone: no other program had put a library into the game's process.\n") !=
        std::string::npos);

  // Steam's overlay in a game started from a Steam library shortcut: listed, never named.
  const std::string overlay = "  2.000 1 I [modules] Injected module: D:\\Steam\\gameoverlayrenderer64.dll (product "
                              "\"Steam\", from the program that started Venture)\n"
                              "  2.000 1 I [modules] Injected modules: none\n";
  text = report(overlay + lost);
  CHECK(text.find("capture or overlay program") == std::string::npos);
  CHECK(text.find("=== Next steps ===\n- Update the graphics driver") != std::string::npos);
  CHECK(text.find("=== Injected modules ===\nAt the last check: none apart from the program that started Venture\n"
                  "D:\\Steam\\gameoverlayrenderer64.dll (product \"Steam\", from the program that started Venture)\n") !=
        std::string::npos);

  // A crash is not blamed on them, and a log from before the check says so.
  text = report(medal + "  3.000 2 E [libc] Fatal signal 11 (SIGSEGV), code 1 in tid 2\n  3.100 1 I [launch] Exit "
                        "code: 139\n");
  CHECK(text.find("=== Likely cause ===\nThe game crashed.") != std::string::npos);
  CHECK(text.find("- A capture or overlay program") == std::string::npos);
  text = report(lost);
  CHECK(text.find("=== Injected modules ===\nNot recorded for this run.\n") != std::string::npos);
  fs::remove_all(data);
}

TEST_CASE("debug report: the game's overrides, effective settings and launch environment") {
  const auto data = fs::temp_directory_path() / ("venture-report-settings-" + std::to_string(current_process_id()));
  fs::remove_all(data);
  fs::create_directories(data / "logs");
  std::ofstream(data / "settings.json")
      << R"({"textureCompression": 1, "keepTranslatedCode": false, "vulkanLayers": ["VK_LAYER_reshade*"],
             "display": {"mirror": "full"},
             "gameDisplay": {"1234": {"resolution": "quest3", "pcAudio": "on", "overlay": "on"},
                             "5678": {"textureCompression": "auto", "textureCompressionThreshold": 70}},
             "controls": {"games": {"1234": {}}}})";
  auto report = [&](std::string app_id) {
    auto file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game",
                                    .app_id = std::move(app_id)});
    std::ifstream in(file, std::ios::binary);
    return std::string{std::istreambuf_iterator<char>(in), {}};
  };
  auto text = report("1234");
  CHECK(text.find("=== Settings for this game ===") != std::string::npos);
  CHECK(text.find("Game overrides:\n  resolution: 1680x1760\n  PC audio: on\n  performance overlay: on\n  controls: ") != std::string::npos);
  CHECK(text.find("  resolution: Quest 3 (1680x1760) (game override)") != std::string::npos);
  CHECK(text.find("  frame rate: the host runtime's rate (global default)") != std::string::npos);
  CHECK(text.find("  mirror: full (global setting), eye left (global default)") != std::string::npos);
  CHECK(text.find("  PC audio: on (game override)") != std::string::npos);
  CHECK(text.find("  performance overlay: on (game override)") != std::string::npos);
  CHECK(text.find("  texture compression: Automatic (global setting), threshold 50% (global default)") !=
        std::string::npos);
  CHECK(text.find("  controls: the game's own") != std::string::npos);
  CHECK(text.find("  keep translated code: off (global setting)") != std::string::npos);
  CHECK(text.find("  overlay blocking: on, except the kept layers VK_LAYER_reshade* (global setting)") !=
        std::string::npos);
  // The environment is the one the launch builds.
  for (const auto &[key, value] : library::launch_environment(library::Settings::load(data), "1234"))
    CHECK(text.find(std::format("  {}={}\n", key, value)) != std::string::npos);
  CHECK(text.find("  VENTURE_JIT_PTC=0\n") != std::string::npos);
  CHECK(text.find("  VENTURE_TEXTURE_COMPRESSION=auto\n") != std::string::npos);

  text = report("5678");
  CHECK(text.find("Game overrides:\n  texture compression: auto\n  texture compression threshold: 70%\n") !=
        std::string::npos);
  CHECK(text.find("  texture compression: Automatic (game override), threshold 70% (game override)") !=
        std::string::npos);
  CHECK(text.find("  controls: the global controls") != std::string::npos);
  CHECK(text.find("  performance overlay: off (global default)") != std::string::npos);

  text = report("");
  CHECK(text.find("Game overrides: (game not identified; the global settings apply)") != std::string::npos);
  fs::remove_all(data);
}

TEST_CASE("debug report: the run's version and settings, earlier runs, log spam and device-loss tests") {
  const auto data = fs::temp_directory_path() / ("venture-report-history-" + std::to_string(current_process_id()));
  fs::remove_all(data);
  fs::create_directories(data / "logs");
  const auto start = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()) - std::chrono::minutes(2);
  std::string log = std::format("  1.000 1 I [launch] Process started at {:%FT%TZ}\n"
                                "  1.001 1 I [launch] Venture 0.0.1-old\n"
                                "  1.002 1 I [launch] Run settings: VENTURE_FOVEATION=fixed VENTURE_JIT_PTC=1\n"
                                "  2.000 2 I [gfx] Foveation: first eye pass foveated\n"
                                "  2.100 2 I [vulkan] Guest device: Example GPU\n",
                                start);
  for (int i = 0; i < 2100; ++i) log += std::format("  3.{:04} 2 W [audio] Underrun at frame {} (0x{:x})\n", i, i * 7, i);
  log += "  9.000 3 E [vulkan-fault] Native Vulkan device lost on guest tid 1024; ending the app as a fatal error\n"
         "  9.100 1 I [launch] Exit code: 1\n";
  std::ofstream(data / "logs" / "runtime-com.example.game.log", std::ios::binary) << log;
  std::ofstream(data / "logs" / "runtime-com.example.game.prev.log", std::ios::binary)
      << std::format("  1.000 1 I [launch] Process started at {:%FT%TZ}\n  1.001 1 I [launch] Venture 0.0.0-older\n"
                     "  5.000 1 I [launch] Exit code: 0 (stop requested)\n",
                     start - std::chrono::hours(1));
  std::ofstream(data / "logs" / "runs.tsv", std::ios::binary)
      << "2026-12-01T10:00:00Z\t2026-12-01T10:20:00Z\tcom.example.game\t0.0.0-older\t0\tstop requested\n"
         "2026-12-01T11:00:00Z\t2026-12-01T11:01:00Z\tcom.other.game\t0.0.0-older\t139\t\n"
         "2026-12-02T10:00:00Z\t2026-12-02T10:05:00Z\tcom.example.game\t0.0.1-old\t1\t\n";
  const auto file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
  std::ifstream in(file, std::ios::binary);
  const std::string text{std::istreambuf_iterator<char>(in), {}};
  CHECK(text.find("Ran on: Venture 0.0.1-old, not this Venture (9.9.9)") != std::string::npos);
  CHECK(text.find("Settings the last run used: VENTURE_FOVEATION=fixed VENTURE_JIT_PTC=1\n") != std::string::npos);
  CHECK(text.find("=== Earlier runs of this game ===\nThe run before the last") != std::string::npos);
  CHECK(text.find(", Venture 0.0.0-older: stopped from Venture") != std::string::npos);
  CHECK(text.find("Runs recorded on this PC (2, UTC, newest last):\n") != std::string::npos);
  CHECK(text.find("  2026-12-01T10:00:00Z to 10:20:00Z  Venture 0.0.0-older  exit 0: exited normally (stop requested)\n") !=
        std::string::npos);
  CHECK(text.find("com.other.game") == std::string::npos);
  CHECK(text.find("=== Most repeated log lines (") != std::string::npos);
  CHECK(text.find("    2100x W [audio] Underrun at frame 0 (0x0)\n") != std::string::npos);
  CHECK(text.find("set Foveated rendering to Off for this game") != std::string::npos);
  CHECK(text.find("turn GPU bounds checks the other way") != std::string::npos);
  CHECK(text.find("=== Busiest programs now") != std::string::npos);
  CHECK(text.find("\nVenture data drive: ") != std::string::npos);
  CHECK(text.find("=== Session facts ===\n  2.100 2 I [vulkan] Guest device: Example GPU\n") != std::string::npos);
  CHECK(text.find(" GiB free of ") != std::string::npos);
  in.close();

  // A run from before the version and settings were logged says so, and a run on this version says nothing.
  std::ofstream(data / "logs" / "runtime-com.example.game.log", std::ios::binary)
      << std::format("  1.000 1 I [launch] Process started at {:%FT%TZ}\n  1.001 1 I [launch] Venture 9.9.9\n"
                     "  3.100 1 I [launch] Exit code: 139\n",
                     start);
  const auto again = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
  in.open(again, std::ios::binary);
  const std::string second{std::istreambuf_iterator<char>(in), {}};
  CHECK(second.find("Ran on:") == std::string::npos);
  CHECK(second.find("Settings the last run used: not recorded") != std::string::npos);
  CHECK(second.find("=== Most repeated log lines") == std::string::npos);
  CHECK(second.find("set Foveated rendering to Off") == std::string::npos);
  in.close();
  fs::remove_all(data);
}

TEST_CASE("debug report: the host XR trace's milestones, state changes and end") {
  const auto data = fs::temp_directory_path() / ("venture-report-xrtrace-" + std::to_string(current_process_id()));
  fs::remove_all(data);
  fs::create_directories(data / "logs");
  const auto start = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()) - std::chrono::minutes(2);
  std::ofstream(data / "logs" / "runtime-com.example.game.log", std::ios::binary)
      << std::format("  1.000 1 I [launch] Process started at {:%FT%TZ}\n  9.000 1 I [launch] Exit code: 0\n", start);
  std::string trace = "# Venture host XR trace, pid 1, started now\n"
                      "    1.0000 5 xrCreateSession 0 30us session=0x1\n";
  for (int i = 0; i < 500; ++i)
    trace += std::format("    {:.4f} 5 xrEndFrame 0 200us session=0x1 display={} blend=1 layers=1 | L0 projection\n",
                         2.0 + i * 0.011, i);
  trace += "    7.5000 5 xrPollEvent 0 3us EVENT session_state=VISIBLE session=0x1 time=5\n"
           "    7.5100 5 xrEndFrame 0 180us BAD(destroyed swapchain 0x9) session=0x1 display=600 blend=1 layers=1\n"
           "    8.0000 7 SECOND 2026-12-08T10:00:00.000Z ram_avail=900M swap_free=0M psi_memory=41.00 frames=12\n"
           "    8.5000 5 xrWaitFrame -2 1200000us FAIL session=0x1\n";
  std::ofstream(data / "logs" / "runtime-com.example.game.log.xrtrace", std::ios::binary) << trace;
  const auto file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
  std::ifstream in(file, std::ios::binary);
  const std::string text{std::istreambuf_iterator<char>(in), {}};
  const auto section = text.find("=== Host XR trace (506 lines, ");
  REQUIRE(section != std::string::npos);
  const auto body = text.substr(section);
  CHECK(body.find("Milestones, events, failures and BAD layers:\n# Venture host XR trace") != std::string::npos);
  CHECK(body.find("xrCreateSession 0 30us") != std::string::npos);
  CHECK(body.find("Around a session state change:\n") != std::string::npos);
  CHECK(body.find("EVENT session_state=VISIBLE") != std::string::npos);
  CHECK(body.find("BAD(destroyed swapchain 0x9)") != std::string::npos);
  CHECK(body.find("Once a second, the last two minutes:\n    8.0000 7 SECOND") != std::string::npos);
  CHECK(body.find("End of the trace:\n") != std::string::npos);
  CHECK(body.find("xrWaitFrame -2 1200000us FAIL") != std::string::npos);
  in.close();
  fs::remove_all(data);
}

TEST_CASE("debug report: the session timeline comes from the whole runtime log") {
  const auto data = fs::temp_directory_path() / ("venture-report-timeline-" + std::to_string(current_process_id()));
  fs::remove_all(data);
  fs::create_directories(data / "logs");
  const auto log = data / "logs" / "runtime-com.example.game.log";
  const auto report = [&] {
    auto file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
    std::ifstream in(file, std::ios::binary);
    return std::string{std::istreambuf_iterator<char>(in), {}};
  };
  {
    std::ofstream out(log, std::ios::binary);
    out << "  1.000 1 I [launch] Process started\n";
    // The log's middle, which the runtime log section cuts, holds the timeline.
    for (int minute = 1; minute <= 200; ++minute) {
      out << std::format("{:7}.000 9 I [timeline] t={}m fps={} worst_frame_ms=9.0 long_frames=0\n", minute * 60,
                         minute, minute < 30 ? 120 : 90);
      for (int i = 0; i < 400; ++i) out << std::format("{:7}.500 3 I [game] filler line {}\n", minute * 60, i);
    }
  }
  auto text = report();
  CHECK(text.find("=== Session timeline (200 minutes, 120 shown) ===") != std::string::npos);
  CHECK(text.find("[timeline] t=1m fps=120") != std::string::npos);
  CHECK(text.find("[timeline] t=200m fps=90") != std::string::npos);
  auto section = text.substr(text.find("=== Session timeline"));
  section = section.substr(0, section.find("\n===", 4));
  std::size_t lines = 0;
  for (std::size_t at = 0; (at = section.find(" [timeline] ", at)) != std::string::npos; ++at) ++lines;
  CHECK(lines == 120);

  // Layer arrangements and session states also come from the whole log.
  {
    std::ofstream out(log, std::ios::binary);
    out << "  1.000 1 I [launch] Process started\n";
    for (int i = 0; i < 2000; ++i) out << std::format("  2.{:03} 3 I [game] filler line {}\n", i % 1000, i);
    out << "  3.000 4 I [xr] Host session state=5\n"
           "  4.000 4 I [xr-layers] layers arrangement #1: 1 layer, blend mode 1; [0] projection flags=0x0 -> host: projection\n";
    for (int i = 0; i < 2000; ++i) out << std::format("  5.{:03} 3 I [game] filler line {}\n", i % 1000, i);
    // The controllers the host reports, with their render models, also survive the cut.
    out << "  6.000 4 I [xr] Controllers: /interaction_profiles/oculus/touch_controller | "
           "/interaction_profiles/oculus/touch_controller; render models a_left | a_right\n";
    for (int i = 0; i < 2000; ++i) out << std::format("  7.{:03} 3 I [game] filler line {}\n", i % 1000, i);
  }
  text = report();
  CHECK(text.find("=== Frame layers and session states (3 lines) ===\n  3.000 4 I [xr] Host session state=5\n"
                  "  4.000 4 I [xr-layers] layers arrangement #1") != std::string::npos);
  CHECK(text.find("projection\n  6.000 4 I [xr] Controllers: /interaction_profiles/oculus/touch_controller") !=
        std::string::npos);
  {
    std::ofstream out(log, std::ios::binary);
    for (int i = 0; i < 300; ++i) out << std::format("{:6}.000 4 I [xr-layers] layers back to arrangement #{}\n", i, i);
  }
  text = report();
  CHECK(text.find("=== Frame layers and session states (300 lines, first and last 60 shown) ===") != std::string::npos);
  CHECK(text.find("arrangement #59\n... 180 lines left out ...\n   240.000") != std::string::npos);
  auto layers = text.substr(text.find("=== Frame layers"));
  layers = layers.substr(0, layers.find("\n===", 4));
  CHECK(layers.find("arrangement #299\n") != std::string::npos);
  CHECK(layers.find("arrangement #60\n") == std::string::npos);

  std::ofstream(log, std::ios::binary) << "  1.000 1 I [launch] Process started\n"
                                          "     60.000 9 I [timeline] t=1m fps=72.0\n";
  text = report();
  CHECK(text.find("=== Session timeline (1 minutes) ===\n     60.000 9 I [timeline] t=1m fps=72.0\n") !=
        std::string::npos);
  fs::remove_all(data);
}

TEST_CASE("debug report: a huge runtime log gives a report that still uploads") {
  const auto data = fs::temp_directory_path() / ("venture-report-huge-" + std::to_string(current_process_id()));
  fs::remove_all(data);
  fs::create_directories(data / "logs");
  const auto log = data / "logs" / "runtime-com.example.game.log";
  {
    // 6000 timeline and 6000 layer lines past the 1 and 2 KiB kept of each, ~25 MB of log.
    std::ofstream out(log, std::ios::binary);
    out << "  1.000 1 I [launch] Process started\n";
    const std::string pad(2100, 'x');
    for (int i = 0; i < 6000; ++i)
      out << std::format("{:7}.000 9 I [timeline] t={}m fps=90 {}\n", i, i, pad)
          << std::format("{:7}.500 4 I [xr-layers] layers back to arrangement #{} {}\n", i, i, pad);
  }
  const auto file = write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
  CHECK(fs::file_size(file) <= 1'000'000);
  std::string text;
  {
    std::ifstream in(file, std::ios::binary);
    text.assign(std::istreambuf_iterator<char>(in), {});
  }
  CHECK(text.find("=== Session timeline (6000 minutes, 120 shown) ===") != std::string::npos);
  CHECK(text.find("[timeline] t=0m ") != std::string::npos);
  CHECK(text.find("[timeline] t=5999m ") != std::string::npos);
  CHECK(text.find("=== Frame layers and session states (6000 lines, first and last 60 shown) ===") !=
        std::string::npos);
  CHECK(text.find("arrangement #59 x") != std::string::npos);
  CHECK(text.find("... 5880 lines left out ...\n   5940.500") != std::string::npos);
  CHECK(text.find("arrangement #5999 x") != std::string::npos);
  fs::remove_all(data);
}

TEST_CASE("debug report: without a game, the last launch is the newest runtime log") {
  const auto data = fs::temp_directory_path() / ("venture-report-latest-" + std::to_string(current_process_id()));
  fs::remove_all(data);
  fs::create_directories(data / "logs");
  CHECK(latest_launched_package(data).empty());
  const auto now = fs::file_time_type::clock::now();
  auto write = [&](const char *name, auto age) {
    std::ofstream(data / "logs" / name) << "x";
    fs::last_write_time(data / "logs" / name, now - age);
  };
  write("runtime-com.example.old.log", std::chrono::hours(2));
  write("runtime-com.example.last.log", std::chrono::hours(1));
  // Side files of a run never name the game.
  write("runtime-com.example.side.console.log", std::chrono::minutes(1));
  write("runtime-com.example.side.prev.log", std::chrono::minutes(1));
  write("launcher.log", std::chrono::minutes(1));
  CHECK(latest_launched_package(data) == "com.example.last");
  fs::remove_all(data);
}
