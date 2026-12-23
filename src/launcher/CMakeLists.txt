# Limit vertex processing to each command's actual range in a build-local
# copy of the pinned SDL3 renderer. Keep the shared ImGui sources read-only.
set(venture_sdl_renderer ${CMAKE_CURRENT_BINARY_DIR}/generated/imgui_impl_sdlrenderer3.cpp)
add_custom_command(OUTPUT ${venture_sdl_renderer}
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/ui/imgui_sdl_renderer.py"
          "${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp" "${venture_sdl_renderer}"
  DEPENDS ui/imgui_sdl_renderer.py ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp VERBATIM)
add_library(venture_imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
  ${venture_sdl_renderer}
  ${imgui_SOURCE_DIR}/misc/freetype/imgui_freetype.cpp)
target_include_directories(venture_imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends ${imgui_SOURCE_DIR}/misc/cpp ${imgui_SOURCE_DIR}/misc/freetype)
target_link_libraries(venture_imgui PUBLIC SDL3::SDL3-static freetype)
target_compile_definitions(venture_imgui PUBLIC IMGUI_ENABLE_FREETYPE IMGUI_USE_WCHAR32)
# Interface translations: i18n/*.po compiled in at build time (cmake/I18n.cmake).
include(${PROJECT_SOURCE_DIR}/cmake/I18n.cmake)
i18n_add_library(venture_i18n SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/i18n)
# The launcher without its window (core.h): the GUI and venture-cli share it.
add_library(venture_launcher_core STATIC core.cpp debug_report.cpp diagnosis.cpp drives.cpp headset_check.cpp host_features.cpp import.cpp mods.cpp sign_in_diag.cpp sign_in_link.cpp store_link.cpp updater.cpp ui/rich_text_parse.cpp ui/text_scripts.cpp ui/touch_fling.cpp)
target_link_libraries(venture_launcher_core PUBLIC venture_common venture_ovrplatform venture_i18n)
if(WIN32)
  target_link_libraries(venture_launcher_core PUBLIC ws2_32)  # sign_in_diag.cpp's test page
endif()
# Store links are looked up again once per version (core.cpp).
target_compile_definitions(venture_launcher_core PRIVATE VENTURE_VERSION="${VENTURE_VERSION_FULL}")
set(venture_gui_sources main.cpp app.cpp ui/style.cpp ui/touch_scroll.cpp ui/views.cpp ui/chrome.cpp ui/logo.cpp ui/rich_text.cpp assets/texture_cache.cpp
  assets/controller_art.cpp
  assets/render_model.cpp)
if(ANDROID)
  # The APK's native library (src/android_app): SDL's Java activity runs the
  # launcher's SDL_main from libventure.so.
  add_library(venture SHARED ${venture_gui_sources})
  target_link_options(venture PRIVATE -Wl,--no-undefined
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/platform/android/exports.map")
  set_property(TARGET venture APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/platform/android/exports.map")
  # All of SDL: its Java classes call natives (JNI_OnLoad's registrations,
  # HIDAPI) that nothing in C++ references.
  target_link_libraries(venture PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,SDL3::SDL3-static>")
else()
  add_executable(venture WIN32 ${venture_gui_sources})
endif()
# The logos ship inside the executable; assets/venture.svg, assets/steam.svg,
# assets/discord.svg and assets/heart.svg are their only sources.
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/assets/venture.svg VENTURE_LOGO_SVG)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/assets/steam.svg STEAM_LOGO_SVG)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/assets/discord.svg DISCORD_LOGO_SVG)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/assets/heart.svg HEART_SVG)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/assets/heart-outline.svg HEART_OUTLINE_SVG)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/assets/venture.svg
  ${CMAKE_CURRENT_SOURCE_DIR}/assets/steam.svg ${CMAKE_CURRENT_SOURCE_DIR}/assets/discord.svg
  ${CMAKE_CURRENT_SOURCE_DIR}/assets/heart.svg ${CMAKE_CURRENT_SOURCE_DIR}/assets/heart-outline.svg)
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/launcher/logo_svg.h
  CONTENT "#pragma once
inline constexpr char kVentureLogoSvg[] = R\"svg(${VENTURE_LOGO_SVG})svg\";
inline constexpr char kSteamLogoSvg[] = R\"svg(${STEAM_LOGO_SVG})svg\";
inline constexpr char kDiscordLogoSvg[] = R\"svg(${DISCORD_LOGO_SVG})svg\";
inline constexpr char kHeartSvg[] = R\"svg(${HEART_SVG})svg\";
inline constexpr char kHeartOutlineSvg[] = R\"svg(${HEART_OUTLINE_SVG})svg\";
" @ONLY)
# The icon font for systems without Segoe's (tools/make_icon_font.py builds it).
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/assets/venture-icons.ttf ICON_FONT_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," ICON_FONT_BYTES "${ICON_FONT_HEX}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/assets/venture-icons.ttf)
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/launcher/icon_font.h
  CONTENT "#pragma once
inline constexpr unsigned char kIconFont[] = {${ICON_FONT_BYTES}};
" @ONLY)
target_include_directories(venture PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_compile_definitions(venture PRIVATE VENTURE_VERSION="${VENTURE_VERSION_FULL}")
target_link_libraries(venture PRIVATE venture_launcher_core venture_imgui webpdecoder)
target_include_directories(venture SYSTEM PRIVATE ${stb_SOURCE_DIR} ${webp_SOURCE_DIR}/src ${nanosvg_SOURCE_DIR}/src)
if(WIN32)
  target_include_directories(venture_launcher_core PRIVATE platform/win32)
  target_link_libraries(venture_launcher_core PUBLIC ole32 user32 advapi32)
  target_sources(venture PRIVATE platform/win32/window_style.cpp platform/win32/folder_dialog.cpp)
  target_include_directories(venture PRIVATE platform/win32)
  target_compile_options(venture PRIVATE -fms-extensions)
  target_link_libraries(venture PRIVATE dwmapi shell32 uuid)
  # The executable's icon (taskbar, Start menu, shortcuts) is rasterized from assets/venture.svg at build time.
  add_executable(venture-make-icon platform/win32/make_icon.cpp)
  set_target_properties(venture-make-icon PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  target_include_directories(venture-make-icon SYSTEM PRIVATE ${stb_SOURCE_DIR} ${nanosvg_SOURCE_DIR}/src)
  set(VENTURE_ICON ${CMAKE_CURRENT_BINARY_DIR}/generated/launcher/venture.ico)
  add_custom_command(OUTPUT ${VENTURE_ICON}
    COMMAND venture-make-icon ${CMAKE_CURRENT_SOURCE_DIR}/assets/venture.svg ${VENTURE_ICON}
    DEPENDS venture-make-icon ${CMAKE_CURRENT_SOURCE_DIR}/assets/venture.svg ${CMAKE_CURRENT_SOURCE_DIR}/ui/app_icon.h VERBATIM)
  file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/launcher/launcher.rc
    CONTENT "1 ICON \"${VENTURE_ICON}\"\n" @ONLY)
  set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/generated/launcher/launcher.rc PROPERTIES OBJECT_DEPENDS ${VENTURE_ICON})
  target_sources(venture PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated/launcher/launcher.rc ${VENTURE_ICON})
elseif(ANDROID)
  target_sources(venture_launcher_core PRIVATE platform/android/headset_play.cpp headset_identity.cpp
    ${PROJECT_SOURCE_DIR}/src/runtime/core/device_identity.cpp)
  target_include_directories(venture_launcher_core PRIVATE ${PROJECT_SOURCE_DIR}/src/runtime)
  if(VENTURE_TEST_XR_FALLBACKS AND VENTURE_TEST_FIXED_POSE)
    target_compile_definitions(venture_launcher_core PRIVATE VENTURE_TEST_FIXED_POSE)
    target_compile_definitions(venture PRIVATE VENTURE_TEST_FIXED_POSE)
    target_include_directories(venture_launcher_core PRIVATE ${PROJECT_SOURCE_DIR}/tests/android)
    target_link_libraries(venture_launcher_core PRIVATE z)
  endif()
  # Games install as the device's own apps (headset_play.h), which defines host_features().
  target_compile_definitions(venture_launcher_core PUBLIC VENTURE_GAMES_AS_DEVICE_APPS=1)
  # The headset check asks the OpenXR runtime through the app's Khronos loader (dlopen).
  target_link_libraries(venture_launcher_core PRIVATE OpenXR::headers)
  # platform_service.cpp holds only JNI entry points: in the library itself, so no archive drops it.
  target_sources(venture PRIVATE platform/android/window_style.cpp platform/android/platform_service.cpp
    platform/android/documents.cpp platform/android/sign_in.cpp)
else()
  # The headset check is shown on Linux arm64 only (headset_check.h); built everywhere here.
  target_sources(venture_launcher_core PRIVATE platform/posix/headset_check.cpp)
  target_sources(venture PRIVATE platform/posix/window_style.cpp)
endif()
if(MINGW)
  target_link_options(venture PRIVATE -municode)
endif()
if(ANDROID)
  return()  # no terminal on a headset
endif()
# venture-cli: the launcher's commands in a terminal, on the same core.
add_executable(venture-cli cli.cpp)
target_compile_definitions(venture-cli PRIVATE VENTURE_VERSION="${VENTURE_VERSION_FULL}")
target_link_libraries(venture-cli PRIVATE venture_launcher_core)
if(MINGW)
  target_link_options(venture-cli PRIVATE -municode)
endif()
