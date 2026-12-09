cmake_minimum_required(VERSION 3.28)
# Populate pinned sources directly rather than configuring a sub-build per pin.
if(POLICY CMP0168)
  if(NOT DEFINED CMAKE_POLICY_DEFAULT_CMP0168)
    set(CMAKE_POLICY_DEFAULT_CMP0168 NEW)
  endif()
  cmake_policy(SET CMP0168 "${CMAKE_POLICY_DEFAULT_CMP0168}")
endif()
project(Venture VERSION 0.3.0 LANGUAGES C CXX)
# A pre-release label ("alpha.1" makes 0.3.0-alpha.1). It shows in the launcher and
# its update check; packages keep the plain numbers, which their formats need.
set(VENTURE_VERSION_SUFFIX "alpha.19.compositor2")
if(VENTURE_VERSION_SUFFIX)
  set(VENTURE_VERSION_FULL "${PROJECT_VERSION}-${VENTURE_VERSION_SUFFIX}")
else()
  set(VENTURE_VERSION_FULL "${PROJECT_VERSION}")
endif()
# All owned generators share this interpreter and its imported target.
find_package(Python3 COMPONENTS Interpreter REQUIRED)

option(VENTURE_BUILD_LAUNCHER "Build the native launcher" ON)
option(VENTURE_BUILD_RUNTIME "Build the game runtime" ON)
option(VENTURE_BUILD_TESTS "Build tests" ON)
# The diagnostic build: the session capture (src/runtime/core/capture.h) on by default.
option(VENTURE_DIAG_BUILD "Build the diagnostic build" OFF)
if(VENTURE_DIAG_BUILD)
  add_compile_definitions(VENTURE_DIAG_BUILD=1)
endif()
# The sign-in diagnostic build: sign_in_diag.h's logging and self-tests on.
option(VENTURE_SIGN_IN_DIAG_BUILD "Build the sign-in diagnostic build" OFF)
if(VENTURE_SIGN_IN_DIAG_BUILD)
  add_compile_definitions(VENTURE_SIGN_IN_DIAG_BUILD=1)
endif()
# The compositor diagnostic build: the host XR trace (src/runtime/xr/host_trace.h) on.
option(VENTURE_XR_TRACE_BUILD "Build the host XR trace diagnostic build" ON)
if(VENTURE_XR_TRACE_BUILD)
  add_compile_definitions(VENTURE_XR_TRACE_BUILD=1)
endif()
# The loader functions src/runtime/xr/host_trace_wrap.cpp wraps (Linux, --wrap).
set(VENTURE_XR_TRACE_FUNCTIONS xrCreateInstance xrDestroyInstance xrCreateSession xrDestroySession xrBeginSession
    xrEndSession xrRequestExitSession xrPollEvent xrWaitFrame xrBeginFrame xrEndFrame xrCreateSwapchain
    xrDestroySwapchain xrEnumerateSwapchainImages xrAcquireSwapchainImage xrWaitSwapchainImage xrReleaseSwapchainImage
    xrCreateReferenceSpace xrCreateActionSpace xrDestroySpace xrAttachSessionActionSets
    xrSuggestInteractionProfileBindings xrLocateViews xrLocateSpace xrSyncActions xrGetActionStateBoolean
    xrGetActionStateFloat xrGetActionStateVector2f xrGetActionStatePose xrApplyHapticFeedback
    xrGetCurrentInteractionProfile)
option(VENTURE_INSTALLED_GAME_TESTS "Register optional tests that scan installed games" OFF)
option(VENTURE_BUILD_ANGLE_SMOKE "Build the native ANGLE Vulkan callback/render smoke test" OFF)
# Android only: just the libraries installed games get (src/android_game), for
# the APK's 32-bit (armeabi-v7a) sub-build.
option(VENTURE_ANDROID_GAME_LIBRARIES "Build only the Android game libraries" OFF)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# No source here (or in a dependency) is a C++20 module. With C++23 and CMake 3.28+,
# Ninja would otherwise run clang-scan-deps on every C++ source and collate the
# results per target (*.ddi -> CXX.dd) before compiling: ~730 CPU-seconds in a fresh
# Windows tree, and one empty .ddi stopped the whole target ("Syntax error: value,
# object or array expected"). Set before any target, dependencies included.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(WIN32)
  enable_language(RC)
  add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00)
  # Ship self-contained executables: libc++/libunwind linked statically, UCRT from the OS.
  add_link_options(-static)
else()
  # A32 identity guests reserve low 4 GiB, so all host code/data must be PIE.
  # Set before dependency targets so their static archives are PIC as well.
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  # CMP0083: executables link as PIE only after this check (tests included).
  include(CheckPIESupported)
  check_pie_supported(LANGUAGES C CXX)
endif()

# Smaller binaries at no cost to speed: each function and object in its own
# section, unreferenced ones dropped at link time, and identical functions whose
# address is never taken folded into one (safe ICF keeps address identity).
# Set before dependency targets so they get it as well.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
  add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-ffunction-sections>" "$<$<COMPILE_LANGUAGE:C,CXX>:-fdata-sections>")
  include(CheckLinkerFlag)
  check_linker_flag(CXX "-Wl,--gc-sections" VENTURE_LINK_GC_SECTIONS)
  if(VENTURE_LINK_GC_SECTIONS)
    add_link_options("-Wl,--gc-sections")
  endif()
  check_linker_flag(CXX "-Wl,--icf=safe" VENTURE_LINK_ICF_SAFE)
  if(VENTURE_LINK_ICF_SAFE)
    add_link_options("-Wl,--icf=safe")
  endif()
endif()

# Keep compiler-generated file names relocatable, including linked dependencies.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX,ASM>:-ffile-prefix-map=${PROJECT_SOURCE_DIR}=.>"
    "$<$<COMPILE_LANGUAGE:C,CXX,ASM>:-ffile-prefix-map=${PROJECT_SOURCE_DIR}/.deps=deps>")
endif()
include(cmake/AgentCache.cmake)
include(cmake/HostLinkPool.cmake)
if(VENTURE_BUILD_RUNTIME)
  include(cmake/FFmpegDependency.cmake)
endif()
include(cmake/ProbeCache.cmake)
include(cmake/Dependencies.cmake)

add_subdirectory(src/common)
if(VENTURE_BUILD_RUNTIME OR VENTURE_BUILD_TESTS OR VENTURE_BUILD_LAUNCHER OR VENTURE_ANDROID_GAME_LIBRARIES)
  add_subdirectory(src/runtime/hle/ovrplatform)
endif()
if(VENTURE_BUILD_RUNTIME)
  add_subdirectory(src/runtime)
endif()
if(VENTURE_BUILD_LAUNCHER)
  add_subdirectory(src/launcher)
endif()
# The Quest compatibility OpenXR layer: shipped in the Android APK, built on
# desktop hosts for its tests against the mock runtime.
if(ANDROID OR (VENTURE_BUILD_TESTS AND VENTURE_BUILD_RUNTIME))
  add_subdirectory(src/quest_layer)
endif()
# The one Venture APK for Android headsets: the launcher plus the pieces
# installed games get (docs/design/native-headsets.md, section 5).
if(ANDROID AND (VENTURE_BUILD_LAUNCHER OR VENTURE_ANDROID_GAME_LIBRARIES))
  add_subdirectory(src/android_game)
endif()
if(ANDROID AND VENTURE_BUILD_LAUNCHER)
  add_subdirectory(src/android_app)
endif()
if(VENTURE_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
if(VENTURE_BUILD_ANGLE_SMOKE)
  add_subdirectory(tools/angle)
endif()

include(cmake/ReleaseLayout.cmake)

# Warnings for Venture's own code (src, tests, tools). Applied per target once
# configuration is done, so dependencies fetched from inside those directories,
# and the JIT (src/jit, Dynarmic and xbyak), keep their own flags.
function(venture_enable_warnings directory)
  cmake_path(RELATIVE_PATH directory BASE_DIRECTORY "${PROJECT_SOURCE_DIR}" OUTPUT_VARIABLE relative)
  if(NOT relative MATCHES "^(src|tests|tools)(/|$)" OR relative MATCHES "^src/jit(/|$)")
    return()
  endif()
  get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
  foreach(target IN LISTS targets)
    get_target_property(type ${target} TYPE)
    if(type MATCHES "^(STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY|EXECUTABLE)$")
      # -Wmissing-field-initializers is off: OpenXR, Vulkan and Win32 structs are
      # written {XR_TYPE_...} / {.sType = ...} on purpose, the rest zero-filled.
      target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:-Wall;-Wextra;-Wno-missing-field-initializers>")
    endif()
  endforeach()
  get_property(children DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
  foreach(child IN LISTS children)
    venture_enable_warnings("${child}")
  endforeach()
endfunction()
function(venture_enable_project_warnings)
  get_property(children DIRECTORY "${PROJECT_SOURCE_DIR}" PROPERTY SUBDIRECTORIES)
  foreach(child IN LISTS children)
    venture_enable_warnings("${child}")
  endforeach()
endfunction()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  cmake_language(DEFER DIRECTORY "${PROJECT_SOURCE_DIR}" CALL venture_enable_project_warnings)
endif()
