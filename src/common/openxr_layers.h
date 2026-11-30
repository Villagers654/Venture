#pragma once
// Registered implicit OpenXR API layers, read the way the Khronos loader reads
// them (src/loader/manifest_file.cpp of the pinned SDK), for the host instance
// and for debug reports.
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace venture::openxr_layers {
struct Manifest {
  std::filesystem::path manifest;
  std::string name;
  std::string library_path;       // as written in the manifest
  std::filesystem::path library;  // absolute, or relative to the manifest resolved; a bare name stays bare
  std::string disable_environment, enable_environment;
  std::map<std::string, std::string> functions;  // the manifest's renamed entry points
  // Why the loader cannot use the layer's files; empty when they look usable.
  // The loader passes over a missing or invalid manifest and a missing library,
  // but a library it cannot load fails xrCreateInstance when no other layer loads.
  std::string problem;
};
// The implicit manifests the loader finds, in its order: Windows HKLM then
// HKCU SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit values whose data is 0;
// elsewhere openxr/1/api_layers/implicit.d in the XDG config and data dirs.
// Registered files that do not exist are listed too (the loader skips them).
std::vector<std::filesystem::path> implicit_manifests();
// The manifest at `path` with its files checked.
Manifest read(const std::filesystem::path &path);
// The manifest from its text; `problem` covers the text only.
Manifest parse(const std::filesystem::path &path, std::string_view text);
// Why `library` cannot be loaded into this process: missing, unreadable, or
// not a library for this architecture; empty when it looks loadable.
std::string library_problem(const std::filesystem::path &library);
// Whether the loader enables the layer in this environment (disable_environment
// unset; enable_environment, when the manifest has one, set).
bool enabled(const Manifest &layer);
// Whether `name` is set in the process environment the loader reads.
bool environment_set(const char *name);
// The module the last "Host exception <code> at <module>+0x<offset>" line in
// `text` names (Venture's crash reporter, both platforms), else empty.
std::string crashed_module(std::string_view text);
// The registered implicit layer whose library is `module` (a file name, as a
// crash names it; case-insensitive on Windows), if any.
std::optional<Manifest> layer_with_library(std::string_view module, const std::vector<Manifest> &layers);
// The registered implicit layer the last host exception in `text` happened in:
// another program's layer that crashed the game, which Venture cannot fix.
std::optional<Manifest> crashed_layer(std::string_view text);

// Installed OpenXR runtimes, for choosing the one a game runs on (the loader
// takes XR_RUNTIME_JSON over the system's active runtime). Windows: HKLM then
// HKCU SOFTWARE\Khronos\OpenXR\1\AvailableRuntimes values whose data is 0;
// elsewhere openxr/1/*.json in the XDG config and data dirs and SteamVR's for
// this CPU in the runtime folders OpenVR's path registry names and in the Steam
// folder. Only manifests that exist, each once, active first.
struct Runtime {
  std::filesystem::path manifest;
  std::string name;  // the manifest's runtime name, else its file name
  bool active = false;
};
std::vector<Runtime> installed_runtimes();
// The manifest the loader uses without XR_RUNTIME_JSON, or empty.
std::filesystem::path active_runtime();
// The runtime name in a manifest, else its file name without extension.
std::string runtime_name(const std::filesystem::path &manifest);
// Platform parts: registered or found manifests (may not exist), and the active one.
std::vector<std::filesystem::path> runtime_manifests();
}  // namespace venture::openxr_layers
