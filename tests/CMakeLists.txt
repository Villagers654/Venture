# Source names are remapped for release builds; fixtures are executable-relative.
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/data/required_rule_catalog.json"
  "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/test-data/required_rule_catalog.json" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/data/steam-shortcuts.vdf"
  "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/test-data/steam-shortcuts.vdf" COPYONLY)
add_executable(venture_report_upload_tests test_main.cpp report_upload_test.cpp)
target_include_directories(venture_report_upload_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(venture_report_upload_tests PRIVATE doctest::doctest)
add_test(NAME report_upload COMMAND venture_report_upload_tests)

add_executable(venture_tests
  test_main.cpp
  test_launcher.cpp
  steam_library_test.cpp
  controls_test.cpp
  paths_test.cpp
  digest_test.cpp
  search_test.cpp
  auth_test.cpp
  sign_in_link_test.cpp
  debug_report_test.cpp
  stall_record_test.cpp
  environment_test.cpp
  log_test.cpp
  dlc_test.cpp
  import_test.cpp
  native_host_test.cpp
  mods_test.cpp
  accounts_test.cpp
  launcher_accounts_test.cpp
  versions_test.cpp
  launcher_settings_test.cpp
  launcher_text_test.cpp
  host_features_test.cpp
  touch_fling_test.cpp
  ${PROJECT_SOURCE_DIR}/src/launcher/ui/touch_fling.cpp

  ${PROJECT_SOURCE_DIR}/src/launcher/ui/rich_text_parse.cpp
  ${PROJECT_SOURCE_DIR}/src/launcher/ui/text_scripts.cpp
  ${PROJECT_SOURCE_DIR}/src/launcher/debug_report.cpp
  ${PROJECT_SOURCE_DIR}/src/launcher/diagnosis.cpp
  ${PROJECT_SOURCE_DIR}/src/launcher/drives.cpp
  ${PROJECT_SOURCE_DIR}/src/launcher/headset_check.cpp
  ${PROJECT_SOURCE_DIR}/src/launcher/host_features.cpp
  ${PROJECT_SOURCE_DIR}/src/launcher/sign_in_diag.cpp
  ${PROJECT_SOURCE_DIR}/src/launcher/sign_in_link.cpp
  ${PROJECT_SOURCE_DIR}/src/launcher/updater.cpp
  broker_test.cpp
  broker_http_test.cpp
  launch_channel_test.cpp
  runtime/hle_marshal_test.cpp
  runtime/process_paths_test.cpp
  runtime/invalidation_gate_test.cpp
  runtime/engine_choice_test.cpp
  ${PROJECT_SOURCE_DIR}/src/runtime/cpu/engine_choice.cpp
  runtime/guest_entry_test.cpp
  ${PROJECT_SOURCE_DIR}/src/runtime/cpu/guest_entry.cpp
  ${PROJECT_SOURCE_DIR}/src/runtime/cpu/stubs.cpp
  runtime/native_entry_test.cpp
  ${PROJECT_SOURCE_DIR}/src/runtime/cpu/native_entry.cpp
  ${PROJECT_SOURCE_DIR}/src/common/sha256_portable.cpp

)
target_include_directories(venture_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/runtime ${CMAKE_CURRENT_SOURCE_DIR}/runtime)
target_link_libraries(venture_tests PRIVATE venture_common doctest::doctest miniz)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
  enable_language(ASM)
  target_sources(venture_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/runtime/cpu/native_entry_a64.S
    runtime/native_a64_test.cpp)
endif()
# Adapts a game APK on the PC as Play on an Android headset does, for the
# emulator test (tools/android/headset_play_test.py --direct).
add_executable(venture_adapt_game android/adapt_game.cpp)
target_link_libraries(venture_adapt_game PRIVATE venture_common)
if(NOT VENTURE_BUILD_RUNTIME)
  # Without the game runtime (the arm64 Linux CI job, the Steam Frame stand-in):
  # the tests of code that already runs on any host. venture_tests needs the runtime.
  add_executable(venture_shared_tests test_main.cpp digest_test.cpp native_host_test.cpp
    runtime/engine_choice_test.cpp runtime/guest_entry_test.cpp runtime/native_entry_test.cpp
    ${PROJECT_SOURCE_DIR}/src/common/sha256_portable.cpp
    ${PROJECT_SOURCE_DIR}/src/runtime/cpu/engine_choice.cpp
    ${PROJECT_SOURCE_DIR}/src/runtime/cpu/guest_entry.cpp
    ${PROJECT_SOURCE_DIR}/src/runtime/cpu/stubs.cpp
    ${PROJECT_SOURCE_DIR}/src/runtime/cpu/native_entry.cpp
    ${PROJECT_SOURCE_DIR}/src/launcher/headset_check.cpp
    touch_fling_test.cpp ${PROJECT_SOURCE_DIR}/src/launcher/ui/touch_fling.cpp)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    # The native entry's routines run for real on an AArch64 host.
    enable_language(ASM)
    target_sources(venture_shared_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/runtime/cpu/native_entry_a64.S)
  endif()
  target_include_directories(venture_shared_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/runtime)
  # The headset a game is told it runs on where it is the device's own app.
  target_sources(venture_shared_tests PRIVATE headset_identity_test.cpp
    ${PROJECT_SOURCE_DIR}/src/launcher/headset_identity.cpp ${PROJECT_SOURCE_DIR}/src/runtime/core/device_identity.cpp)
  target_link_libraries(venture_shared_tests PRIVATE venture_common doctest::doctest miniz)
  add_test(NAME shared_code COMMAND venture_shared_tests --duration=true)
endif()
if(TARGET venture_imgui)
  # A finger on the launcher's lists, against a real ImGui context.
  foreach(_tests venture_tests venture_shared_tests)
    if(TARGET ${_tests})
      target_sources(${_tests} PRIVATE path_label_test.cpp touch_scroll_test.cpp ${PROJECT_SOURCE_DIR}/src/launcher/ui/touch_scroll.cpp)
      target_link_libraries(${_tests} PRIVATE venture_imgui)
    endif()
  endforeach()
endif()
if(TARGET venture_steam)
  target_sources(venture_tests PRIVATE runtime/steam_cpp_test.cpp)
  target_link_libraries(venture_tests PRIVATE venture_steam)
endif()
if(NOT TARGET venture_i18n)
  # Tests link updater.cpp even in runtime-only builds.
  include(${PROJECT_SOURCE_DIR}/cmake/I18n.cmake)
  i18n_add_library(venture_i18n SOURCE_DIR ${PROJECT_SOURCE_DIR}/src/launcher/i18n)
endif()
target_sources(venture_tests PRIVATE i18n_test.cpp)
target_link_libraries(venture_tests PRIVATE venture_i18n)
if(VENTURE_BUILD_LAUNCHER)
  # Store links of imported APKs, with the shipped package -> app id pairs.
  target_sources(venture_tests PRIVATE store_link_test.cpp ${PROJECT_SOURCE_DIR}/src/launcher/store_link.cpp)
  target_include_directories(venture_tests PRIVATE ${PROJECT_BINARY_DIR}/src/launcher/generated)
  target_compile_definitions(venture_tests PRIVATE VENTURE_TEST_STEAM_ART)
  foreach(format png webp)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/data/steam-art.${format}"
      "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/test-data/steam-art.${format}" COPYONLY)
  endforeach()
endif()
if(VENTURE_BUILD_LAUNCHER)
  # The Controls page's turnable controller models.
  add_executable(venture_controller_art_tests controller_art_test.cpp
    ${PROJECT_SOURCE_DIR}/src/launcher/assets/controller_art.cpp
    ${PROJECT_SOURCE_DIR}/src/launcher/assets/render_model.cpp)
  target_include_directories(venture_controller_art_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
  target_include_directories(venture_controller_art_tests SYSTEM PRIVATE ${stb_SOURCE_DIR})
  target_link_libraries(venture_controller_art_tests PRIVATE venture_common doctest::doctest)
  # The WebXR models the launcher downloads, fetched once per machine into the
  # shared cache (or this tree) so the test runs offline after configure.
  if(VENTURE_FETCH_CACHE_DIR)
    set(_venture_controller_models "${VENTURE_FETCH_CACHE_DIR}/webxr-input-profiles-1.0.20")
  else()
    set(_venture_controller_models "${CMAKE_BINARY_DIR}/webxr-input-profiles-1.0.20")
  endif()
  file(TO_CMAKE_PATH "${_venture_controller_models}" _venture_controller_models)
  file(STRINGS "${PROJECT_SOURCE_DIR}/src/launcher/assets/controllers/models.txt" _venture_model_rows REGEX "^[a-z0-9]")
  foreach(_row IN LISTS _venture_model_rows)
    string(REGEX REPLACE "[ \t]+" ";" _row "${_row}")
    list(GET _row 2 _path)
    list(GET _row 3 _sha)
    string(SUBSTRING "${_sha}" 0 16 _short)
    set(_file "${_venture_controller_models}/${_short}.glb")
    if(NOT EXISTS "${_file}")
      file(DOWNLOAD "https://cdn.jsdelivr.net/npm/@webxr-input-profiles/assets@1.0.20/dist/profiles/${_path}"
        "${_file}.part" EXPECTED_HASH SHA256=${_sha} STATUS _status)
      list(GET _status 0 _code)
      if(_code EQUAL 0)
        file(RENAME "${_file}.part" "${_file}")
      else()
        file(REMOVE "${_file}.part")
        message(STATUS "Controller model ${_path} not downloaded; the art test downloads it")
      endif()
    endif()
  endforeach()
  target_compile_definitions(venture_controller_art_tests PRIVATE
    VENTURE_TEST_CONTROLLER_MODELS="${_venture_controller_models}")
  add_test(NAME controller_art COMMAND venture_controller_art_tests)
  # The real settings command and the play command's child environment, with a
  # probe standing in for the runtime. No account, game runtime or headset.
  add_executable(venture_passthrough_launch_probe passthrough/launch_probe.cpp)
  target_link_libraries(venture_passthrough_launch_probe PRIVATE venture_common)
  if(NOT TARGET Python3::Interpreter)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
  endif()
  add_test(NAME launcher_settings_cli COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/launcher_settings_test.py"
    "$<TARGET_FILE:venture-cli>")
  add_test(NAME launcher_library_scroll COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/launcher_library_test.py"
    "$<TARGET_FILE:venture>")
  add_dependencies(venture_passthrough_launch_probe venture-cli)
endif()
if(VENTURE_BUILD_LAUNCHER AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(venture_launcher_video_tests launcher_video_test.cpp
    ${PROJECT_SOURCE_DIR}/src/launcher/platform/posix/window_style.cpp
    ${PROJECT_SOURCE_DIR}/src/launcher/ui/chrome.cpp)
  target_include_directories(venture_launcher_video_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
  target_link_libraries(venture_launcher_video_tests PRIVATE venture_common SDL3::SDL3-static doctest::doctest)
  add_test(NAME launcher_video_driver COMMAND venture_launcher_video_tests)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_library(VENTURE_SYSTEMD_LIBRARY systemd)
  find_path(VENTURE_SD_BUS_INCLUDE systemd/sd-bus.h)
  if(VENTURE_SYSTEMD_LIBRARY AND VENTURE_SD_BUS_INCLUDE)
    # The fake portal links sd-bus directly; the clients under test load it at run time.
    add_executable(venture_dbus_portal_tests dbus_portal_test.cpp)
    target_include_directories(venture_dbus_portal_tests PRIVATE ${PROJECT_SOURCE_DIR}/src ${VENTURE_SD_BUS_INCLUDE})
    target_link_libraries(venture_dbus_portal_tests PRIVATE venture_common doctest::doctest ${VENTURE_SYSTEMD_LIBRARY})
    add_test(NAME dbus_portal_clients COMMAND venture_dbus_portal_tests)
  endif()
  # The runtime's SDL3 audio backend under a private PipeWire.
  add_executable(venture_audio_pipewire_tests audio_pipewire_test.cpp
    ${PROJECT_SOURCE_DIR}/src/runtime/audio/miniaudio_impl.c
    ${PROJECT_SOURCE_DIR}/src/runtime/platform/posix/audio_sdl.cpp)
  target_include_directories(venture_audio_pipewire_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/runtime)
  target_include_directories(venture_audio_pipewire_tests SYSTEM PRIVATE ${miniaudio_SOURCE_DIR})
  target_compile_definitions(venture_audio_pipewire_tests PRIVATE MA_NO_DECODING MA_NO_ENCODING
    MA_NO_RESOURCE_MANAGER MA_NO_NODE_GRAPH MA_NO_ENGINE MA_NO_GENERATION
    MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_CUSTOM MA_ENABLE_NULL)
  target_link_libraries(venture_audio_pipewire_tests PRIVATE SDL3::SDL3-static nlohmann_json::nlohmann_json
    doctest::doctest ${CMAKE_DL_LIBS} m)
  add_test(NAME audio_pipewire_routing COMMAND venture_audio_pipewire_tests)
endif()
add_executable(venture_broker_child broker_child.cpp)
target_link_libraries(venture_broker_child PRIVATE venture_common)
add_dependencies(venture_tests venture_broker_child)
target_compile_definitions(venture_tests PRIVATE VENTURE_BROKER_CHILD="$<TARGET_FILE:venture_broker_child>")
add_executable(venture_launch_channel_child launch_channel_child.cpp)
target_link_libraries(venture_launch_channel_child PRIVATE venture_common)
add_dependencies(venture_tests venture_launch_channel_child)
target_compile_definitions(venture_tests PRIVATE VENTURE_LAUNCH_CHANNEL_CHILD="$<TARGET_FILE:venture_launch_channel_child>")
if(TARGET venture_hle)
  file(GLOB LIBC_A_TEST_SOURCES CONFIGURE_DEPENDS runtime/libc_a_*_test.cpp runtime/libc_b_*_test.cpp)
  target_sources(venture_tests PRIVATE ${LIBC_A_TEST_SOURCES} runtime/ossdk_test.cpp runtime/memory_pressure_test.cpp runtime/session_timeline_test.cpp runtime/frame_path_test.cpp runtime/gpu_frames_test.cpp runtime/hot_spots_test.cpp)
  target_link_libraries(venture_tests PRIVATE venture_hle)
  add_test(NAME frame_path_worker_exit COMMAND venture_tests
    "--test-case=frame path and sampling workers exit with the process" --no-skip=true)
  # The idle reporting interval is 60 s. Shutdown must interrupt that wait.
  set_tests_properties(frame_path_worker_exit PROPERTIES TIMEOUT 30 ENVIRONMENT "VENTURE_FRAME_PATH=1;VENTURE_HOT_SPOTS=1")
  target_compile_definitions(venture_tests PRIVATE VENTURE_TEST_CRASH_REPORT)
  target_compile_definitions(venture_tests PRIVATE VENTURE_LIBC_B_TEST_ROOT="${CMAKE_CURRENT_BINARY_DIR}/libc-b-fixtures")
endif()
target_sources(venture_tests PRIVATE runtime/loader_lifecycle_test.cpp)
# Every source partition runs once; supervisor deadlines overlap in isolated roots.
set(venture_test_partitions venture_tests)
set(venture_test_split_filters)
foreach(source core_restart core_thread_failure core_heap_exec jit_cache vulkan vulkan_texture vulkan_fastpath)
  set(filter "*${source}_test.cpp")
  add_test(NAME venture_tests_${source} COMMAND venture_tests "--source-file=${filter}" --duration=true)
  list(APPEND venture_test_partitions venture_tests_${source})
  list(APPEND venture_test_split_filters "${filter}")
endforeach()
list(JOIN venture_test_split_filters "," venture_test_split_filter)
# The JIT block list case runs only in its own test (jit_block_list): it rewrites a fixed
# fixture directory, and two processes sharing it race each other's replaces.
add_test(NAME venture_tests COMMAND venture_tests "--source-file-exclude=${venture_test_split_filter}" "--test-case-exclude=JIT block list*" --duration=true)
set_tests_properties(venture_tests_core_restart PROPERTIES COST 1500)
# The JIT cache partition again with the register allocator's full-slot checks on (environment appended below).
add_test(NAME venture_tests_jit_cache_alloc_checks COMMAND venture_tests "--source-file=*jit_cache_test.cpp" --duration=true)
set_tests_properties(venture_tests_jit_cache_alloc_checks PROPERTIES COST 40)
list(APPEND venture_test_partitions venture_tests_jit_cache_alloc_checks)
add_test(NAME libc_numeric_null_input COMMAND venture_tests
  "--test-case=libc A null integer input delivers a recoverable guest SIGSEGV")
list(APPEND venture_test_partitions libc_numeric_null_input)
set_tests_properties(venture_tests_vulkan_fastpath PROPERTIES COST 20)

if(NOT TARGET Python3::Interpreter)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
endif()
add_test(NAME probe_cache COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/probe_cache_test.py")
add_test(NAME fetch_cache COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/fetch_cache_test.py")
set_tests_properties(fetch_cache PROPERTIES TIMEOUT 1800)

add_test(NAME compiler_cache COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/ccache_test.py")
set_tests_properties(compiler_cache PROPERTIES TIMEOUT 600)
# Windows release import allowlist; synthetic PE files, so it runs on any host.
get_filename_component(venture_compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
find_program(VENTURE_LLVM_READOBJ NAMES llvm-readobj HINTS "${venture_compiler_dir}")
add_test(NAME package_imports COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/package_imports_test.py"
  $<$<BOOL:${VENTURE_LLVM_READOBJ}>:${VENTURE_LLVM_READOBJ}>)
set_tests_properties(package_imports PROPERTIES SKIP_RETURN_CODE 77)
# Windows zip/installer tooling; the installer is built when makensis is found.
find_program(VENTURE_MAKENSIS NAMES makensis HINTS "${PROJECT_SOURCE_DIR}/.deps/nsis")
add_test(NAME windows_installer COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/windows_installer_test.py"
  $<$<BOOL:${VENTURE_MAKENSIS}>:${VENTURE_MAKENSIS}>)
if(TARGET venture_runtime)
  add_executable(venture_engine_defaults_tests test_main.cpp runtime/engine_defaults_test.cpp)
  target_link_libraries(venture_engine_defaults_tests PRIVATE venture_runtime doctest::doctest)
  add_test(NAME engine_renderer_defaults COMMAND venture_engine_defaults_tests)
  add_executable(venture_java_script_loader_tests test_main.cpp runtime/java_script_loader_test.cpp)
  target_link_libraries(venture_java_script_loader_tests PRIVATE venture_runtime doctest::doctest)
  add_test(NAME java_script_loader COMMAND venture_java_script_loader_tests)
  add_executable(venture_module_iteration_tests test_main.cpp runtime/module_iteration_test.cpp)
  target_link_libraries(venture_module_iteration_tests PRIVATE venture_hle venture_java doctest::doctest)
  add_test(NAME guest_module_iteration COMMAND venture_module_iteration_tests)
  add_executable(venture_process_image_a32_tests runtime/a32_memory_main.cpp runtime/process_image_a32_test.cpp)
  target_link_libraries(venture_process_image_a32_tests PRIVATE venture_hle venture_java doctest::doctest)
  add_test(NAME process_image_a32 COMMAND venture_process_image_a32_tests)
  # Freestanding, synthetic C API fixtures: no SDK, engine or guest game code.
  set(engine_policy_fixture "${CMAKE_CURRENT_BINARY_DIR}/engine-policy/libCrySystem.so")
  add_custom_command(OUTPUT "${engine_policy_fixture}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/engine-policy"
    COMMAND "${CMAKE_CXX_COMPILER}" --target=aarch64-none-linux-gnu
      -nostdlib -fuse-ld=lld -shared -fPIC -fno-builtin -fno-exceptions -fno-rtti -O1
      -Wl,-soname,libCrySystem.so "${CMAKE_CURRENT_SOURCE_DIR}/runtime/engine_policy_guest.cpp"
      -o "${engine_policy_fixture}"
    DEPENDS runtime/engine_policy_guest.cpp VERBATIM)
  add_custom_target(venture_engine_policy_guest DEPENDS "${engine_policy_fixture}")
  add_executable(venture_engine_policy_tests test_main.cpp runtime/engine_policy_test.cpp)
  target_link_libraries(venture_engine_policy_tests PRIVATE venture_runtime doctest::doctest)
  target_compile_definitions(venture_engine_policy_tests PRIVATE VENTURE_ENGINE_POLICY_FIXTURE="${engine_policy_fixture}")
  add_dependencies(venture_engine_policy_tests venture_engine_policy_guest)
  add_test(NAME engine_frame_pacing COMMAND venture_engine_policy_tests)
  add_executable(venture_terminal_exit_child runtime/terminal_exit_child.cpp)
  target_link_libraries(venture_terminal_exit_child PRIVATE venture_runtime venture_vulkan)
  add_test(NAME terminal_guest_exit COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/terminal_guest_exit_test.py" "$<TARGET_FILE:venture_terminal_exit_child>")
  # Loaded baseline maxima: terminal 1.60 s, media 2.76 s, diagnostics 2.40 s;
  # fleet failures exhausted 25-45 s before completion. Allow startup/worker
  # scheduling and the inner hang watchdog to report a useful failure.
  set_tests_properties(terminal_guest_exit PROPERTIES TIMEOUT 300)

endif()
# The source catalog matches the marked strings and every translation checks out.
add_test(NAME i18n_catalogs COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/i18n_check.py")
# The Android APK's packaging helpers and device-free APK checks (tools/android).
add_test(NAME android_apk COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/android_apk_test.py")
# Only an explicitly selected physical headset may receive the test games.
add_test(NAME android_headset COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/android/headset_play_test.py"
  --hardware --host-build-dir "${CMAKE_BINARY_DIR}")
set_tests_properties(android_headset PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" SKIP_RETURN_CODE 77)
# The Linux Flatpak's Steam and SteamVR permissions and its entry point (tools/packaging/linux).
add_test(NAME flatpak_wrapper COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/flatpak_wrapper_test.py")
foreach(abi IN ITEMS a64 a32)
  add_executable(venture_replacement_exports_${abi} test_main.cpp runtime/replacement_exports_test.cpp)
  target_link_libraries(venture_replacement_exports_${abi} PRIVATE venture_hle doctest::doctest)
  if(abi STREQUAL "a32")
    target_compile_definitions(venture_replacement_exports_${abi} PRIVATE VENTURE_REPLACEMENT_FIXTURE_A32=1)
  endif()
  if(WIN32)
    target_sources(venture_replacement_exports_${abi} PRIVATE "${PROJECT_SOURCE_DIR}/src/runtime/platform/win32/low_memory_startup.cpp")
    target_link_options(venture_replacement_exports_${abi} PRIVATE "LINKER:--entry=venture_low_memory_startup")
  else()
    set_property(TARGET venture_replacement_exports_${abi} PROPERTY POSITION_INDEPENDENT_CODE ON)
    target_link_options(venture_replacement_exports_${abi} PRIVATE -pie)
  endif()
  add_test(NAME replacement_exports_${abi} COMMAND venture_replacement_exports_${abi} "--test-case=replacement exports*")
endforeach()
add_executable(venture_guest_unwind_runner runtime/guest_unwind_runner.cpp)
target_link_libraries(venture_guest_unwind_runner PRIVATE venture_hle)
if(WIN32)
  target_sources(venture_guest_unwind_runner PRIVATE "${PROJECT_SOURCE_DIR}/src/runtime/platform/win32/low_memory_startup.cpp")
  target_link_options(venture_guest_unwind_runner PRIVATE "LINKER:--entry=venture_low_memory_startup")
else()
  set_property(TARGET venture_guest_unwind_runner PROPERTY POSITION_INDEPENDENT_CODE ON)
  target_link_options(venture_guest_unwind_runner PRIVATE -pie)
endif()
if(WIN32)
  set(unwind_clang "${PROJECT_SOURCE_DIR}/.deps/android-ndk/toolchains/llvm/prebuilt/windows-x86_64/bin/clang++.exe")
else()
  set(unwind_clang "${PROJECT_SOURCE_DIR}/.deps/android-ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/clang++")
endif()
if(EXISTS "${unwind_clang}")
  foreach(abi IN ITEMS a64 a32)
    if(abi STREQUAL "a64")
      set(unwind_target aarch64-linux-android23)
    else()
      set(unwind_target armv7a-linux-androideabi23)
    endif()
    set(unwind_fixture "${CMAKE_CURRENT_BINARY_DIR}/signal-unwind/${abi}/libsignal_unwind.so")
    add_custom_command(OUTPUT "${unwind_fixture}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/signal-unwind/${abi}"
      COMMAND "${unwind_clang}" --target=${unwind_target} -shared -fPIC -O1 -g
        -fexceptions -funwind-tables -fno-omit-frame-pointer -static-libstdc++ -Wl,--no-undefined
        "${CMAKE_CURRENT_SOURCE_DIR}/guest/src/signal_unwind.cpp" -o "${unwind_fixture}"
      DEPENDS guest/src/signal_unwind.cpp VERBATIM)
    add_custom_target(signal_unwind_${abi}_fixture DEPENDS "${unwind_fixture}")
    add_dependencies(venture_guest_unwind_runner signal_unwind_${abi}_fixture)
    set(ack_fixture "${CMAKE_CURRENT_BINARY_DIR}/signal-unwind/${abi}/libcond_signal_ack.so")
    add_custom_command(OUTPUT "${ack_fixture}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/signal-unwind/${abi}"
      COMMAND "${unwind_clang}" --target=${unwind_target} -x c -nostdlib++ -shared -fPIC -O1
        -Wl,--no-undefined "${CMAKE_CURRENT_SOURCE_DIR}/guest/src/cond_signal_ack.c" -o "${ack_fixture}"
      DEPENDS guest/src/cond_signal_ack.c VERBATIM)
    add_custom_target(cond_signal_ack_${abi}_fixture DEPENDS "${ack_fixture}")
    add_dependencies(venture_guest_unwind_runner cond_signal_ack_${abi}_fixture)
  endforeach()
endif()
add_test(NAME guest_signal_unwind COMMAND "${Python3_EXECUTABLE}"
  "${CMAKE_CURRENT_SOURCE_DIR}/runtime/signal_unwind_test.py"
  "$<TARGET_FILE:venture_guest_unwind_runner>" "${CMAKE_CURRENT_BINARY_DIR}/signal-unwind")
set_tests_properties(guest_signal_unwind PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
add_test(NAME venture_data_paths COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/venture_paths_test.py")
add_test(NAME launcher_icon_font COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/icon_font_test.py")
add_test(NAME ffmpeg_cache COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/ffmpeg_cache_test.py")
add_executable(venture_paths_migration_child paths_migration_child.cpp)
target_link_libraries(venture_paths_migration_child PRIVATE venture_common)
add_test(NAME venture_data_migration COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/data_migration_test.py" "$<TARGET_FILE:venture_paths_migration_child>")
set_tests_properties(venture_data_migration PROPERTIES TIMEOUT 300)
add_executable(venture_environment_child environment_child.cpp)
target_link_libraries(venture_environment_child PRIVATE venture_common)
add_dependencies(venture_tests venture_environment_child)
target_compile_definitions(venture_tests PRIVATE VENTURE_ENVIRONMENT_CHILD="$<TARGET_FILE:venture_environment_child>")
if(VENTURE_JAVA_HOME)
  add_test(NAME venture_host_environment COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/host_environment_test.py" "${VENTURE_JAVA_HOME}" "$<TARGET_FILE:venture_environment_child>")
endif()
if(TARGET venture_runtime)

  add_executable(venture_crash_report_child runtime/crash_report_child.cpp)
  target_link_libraries(venture_crash_report_child PRIVATE venture_runtime)
  if(WIN32)
    target_sources(venture_crash_report_child PRIVATE "${PROJECT_SOURCE_DIR}/src/runtime/platform/win32/low_memory_startup.cpp")
    target_link_options(venture_crash_report_child PRIVATE "LINKER:--entry=venture_low_memory_startup")
  endif()
  add_test(NAME venture_crash_report COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/runtime/crash_report_test.py"
    "$<TARGET_FILE:venture_crash_report_child>" "${CMAKE_CURRENT_BINARY_DIR}/crash-report-evidence")
  set_tests_properties(venture_crash_report PROPERTIES TIMEOUT 420 RUN_SERIAL TRUE)
endif()
# Fatal-signal cases end their process, so each runs alone.
add_test(NAME debuggerd_chained_fault COMMAND venture_tests
  "--test-case=debuggerd ends a fault whose crash reporter chains and returns" --no-skip=true)
add_test(NAME debuggerd_chained_abort COMMAND venture_tests
  "--test-case=debuggerd re-raises SIGABRT for a crash reporter that chains and returns" --no-skip=true)
add_test(NAME unresolved_fault_limit COMMAND venture_tests
  "--test-case=a returning handler whose chain ends in SIG_DFL cannot spin on one fault" --no-skip=true)
add_test(NAME debuggerd_oneshot_siginfo COMMAND venture_tests
  "--test-case=debuggerd reports the fault for a one-shot SA_SIGINFO crash reporter" --no-skip=true)
add_test(NAME debuggerd_unhandled_summary COMMAND venture_tests
  "--test-case=a fault delivered straight to debuggerd keeps the sentinel's summary line" --no-skip=true)

if(TARGET dynarmic)
  add_executable(venture_fp_round_tests runtime/fp_round_test.cpp)
  target_link_libraries(venture_fp_round_tests PRIVATE dynarmic doctest::doctest)
  add_test(NAME fp_round_semantics COMMAND venture_fp_round_tests)
  add_test(NAME dynarmic COMMAND venture_dynarmic_tests)
  target_link_libraries(venture_tests PRIVATE dynarmic merry::mcl tsl::robin_map)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|amd64|x86_64|x64")
    # These exercise the x64 backend's code cache, block list and portable blocks.
    target_sources(venture_tests PRIVATE runtime/jit_memory_test.cpp runtime/jit_cache_test.cpp runtime/jit_block_list_test.cpp)
    add_test(NAME jit_block_list COMMAND venture_tests "--test-case=JIT block list*")
    set_tests_properties(jit_block_list PROPERTIES ENVIRONMENT "VENTURE_JIT_PRETRANSLATE=1")
    target_link_libraries(venture_tests PRIVATE xbyak::xbyak)
  endif()

  if(WIN32)

    add_executable(venture_rcpc_reference runtime/rcpc_reference.cpp)
    target_link_libraries(venture_rcpc_reference PRIVATE dynarmic nlohmann_json::nlohmann_json)
    add_test(NAME rcpc_reference COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rcpc_reference_test.py"
      --clang "${CMAKE_C_COMPILER}" --objcopy "${CMAKE_OBJCOPY}" --driver "$<TARGET_FILE:venture_rcpc_reference>")
    set_tests_properties(rcpc_reference PROPERTIES TIMEOUT 90)
  endif()

  add_executable(venture_jit_ir_equivalence runtime/jit_ir_equivalence.cpp)
  target_link_libraries(venture_jit_ir_equivalence PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_ir_equivalence SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_executable(venture_jit_nzcv_lea_test runtime/jit_nzcv_lea_test.cpp)
  target_link_libraries(venture_jit_nzcv_lea_test PRIVATE dynarmic)
  add_test(NAME jit_nzcv_lea COMMAND venture_jit_nzcv_lea_test)
  # Half of each seed runs the shipped configuration (check_halt_on_memory_access,
  # default passes), half without it; both memory modes are cross-checked.
  foreach(seed IN ITEMS 0x495246555a5a)
    add_test(NAME jit_ir_equivalence_${seed} COMMAND venture_jit_ir_equivalence --seed ${seed} --count 2048
      --halt-on-memory both --cross-memory-mode --output "${PROJECT_BINARY_DIR}/jit-ir-equivalence/${seed}")
    set_tests_properties(jit_ir_equivalence_${seed} PROPERTIES TIMEOUT 120 LABELS "cpu;jit")
  endforeach()
  # The register allocator's full-slot consistency checks (single definition, released untouched slots) run only
  # with VENTURE_JIT_CHECK_ALLOC_SCOPE=1, so one seed and the JIT cache partition run again with them on.
  add_test(NAME jit_ir_equivalence_alloc_checks COMMAND venture_jit_ir_equivalence --seed 0x495246555a5a --count 2048
    --halt-on-memory both --cross-memory-mode --output "${PROJECT_BINARY_DIR}/jit-ir-equivalence/alloc-checks")
  set_tests_properties(jit_ir_equivalence_alloc_checks PROPERTIES TIMEOUT 120 LABELS "cpu;jit"
    ENVIRONMENT "VENTURE_JIT_CHECK_ALLOC_SCOPE=1")
endif()

# One immutable guest ISA per process; never mix the A32 arena with A64 fixtures.
if(TARGET venture_runtime AND TARGET venture_hle)

  if(WIN32)

  else()

  endif()

  add_executable(venture_a32_abi_tests runtime/a32_memory_main.cpp runtime/core_a32_abi_test.cpp runtime/libc_a32_test.cpp
    runtime/zlib_a32_test.cpp runtime/a32_signal_test.cpp)
  target_link_libraries(venture_a32_abi_tests PRIVATE venture_runtime venture_hle doctest::doctest)
  if(EXISTS "${unwind_clang}")
    set(personality_fixture "${CMAKE_CURRENT_BINARY_DIR}/signal-unwind/a32/libcondition_personality.so")
    add_custom_command(OUTPUT "${personality_fixture}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/signal-unwind/a32"
      COMMAND "${unwind_clang}" --target=armv7a-linux-androideabi23 -x c -std=c11 -O1 -shared -fPIC -nostdlib
        "${CMAKE_CURRENT_SOURCE_DIR}/guest/src/condition_personality.c" -lc -ldl -o "${personality_fixture}"
      DEPENDS guest/src/condition_personality.c VERBATIM)
    add_custom_target(a32_condition_personality_fixture DEPENDS "${personality_fixture}")
    add_dependencies(venture_a32_abi_tests a32_condition_personality_fixture)
    target_compile_definitions(venture_a32_abi_tests PRIVATE VENTURE_A32_PERSONALITY_FIXTURE="${personality_fixture}")
  endif()
  target_compile_options(venture_a32_abi_tests PRIVATE -Wall -Wextra)
  # Clang-compiled ARMv7 code calling the system libstdc++.so (guards, operator
  # new/delete) and libc exports through the real runtime, without an NDK.
  find_program(VENTURE_JNI_FIXTURE_CLANG NAMES clang HINTS "${PROJECT_SOURCE_DIR}/.deps/llvm-mingw/bin")
  find_program(VENTURE_JNI_FIXTURE_LLD NAMES ld.lld HINTS "${PROJECT_SOURCE_DIR}/.deps/llvm-mingw/bin")
  if(VENTURE_JNI_FIXTURE_CLANG AND VENTURE_JNI_FIXTURE_LLD AND TARGET venture-runtime)
    set(a32_cxx_dir "${CMAKE_CURRENT_BINARY_DIR}/a32-cxx-libc")
    set(a32_cxx_fixture "${a32_cxx_dir}/libvtest_a32_cxx_libc.so")
    set(a32_cxx_flags --target=armv7a-linux-androideabi23 -marm -mfloat-abi=softfp -O2 -fPIC -nostdlib -shared
      -fuse-ld=${VENTURE_JNI_FIXTURE_LLD} -Wl,--hash-style=sysv)
    add_custom_command(OUTPUT "${a32_cxx_fixture}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${a32_cxx_dir}/stubs"
      COMMAND "${VENTURE_JNI_FIXTURE_CLANG}" ${a32_cxx_flags} -x c "${CMAKE_CURRENT_SOURCE_DIR}/guest/a32_soname_stub.c"
        -Wl,-soname,libc.so -o "${a32_cxx_dir}/stubs/libc.so"
      COMMAND "${VENTURE_JNI_FIXTURE_CLANG}" ${a32_cxx_flags} -x c "${CMAKE_CURRENT_SOURCE_DIR}/guest/a32_soname_stub.c"
        -Wl,-soname,libstdc++.so -o "${a32_cxx_dir}/stubs/libstdc++.so"
      COMMAND "${VENTURE_JNI_FIXTURE_CLANG}" ${a32_cxx_flags} -x c++ -std=c++17 -fno-exceptions -fno-rtti -fno-builtin
        -Wall -Werror "${CMAKE_CURRENT_SOURCE_DIR}/guest/a32_cxx_libc.cpp" -x none
        -Wl,--no-as-needed "${a32_cxx_dir}/stubs/libc.so" "${a32_cxx_dir}/stubs/libstdc++.so" -o "${a32_cxx_fixture}"
      DEPENDS guest/a32_cxx_libc.cpp guest/a32_soname_stub.c VERBATIM)
    add_custom_target(a32_cxx_libc_fixture ALL DEPENDS "${a32_cxx_fixture}")
    add_test(NAME a32_cxx_libc_guest COMMAND venture-runtime --run-guest-test "${a32_cxx_fixture}"
      --test-dir "${a32_cxx_dir}/run")
    set_tests_properties(a32_cxx_libc_guest PROPERTIES TIMEOUT 60
      ENVIRONMENT "VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/a32-cxx-libc/data")
  endif()
  add_executable(venture_a32_memory_tests runtime/a32_memory_main.cpp runtime/a32_memory_test.cpp)
  target_link_libraries(venture_a32_memory_tests PRIVATE venture_runtime venture_hle doctest::doctest)
  target_compile_options(venture_a32_memory_tests PRIVATE -Wall -Wextra)
  add_executable(venture_thread_heap_cleanup_tests runtime/a32_memory_main.cpp runtime/thread_heap_cleanup_test.cpp)
  target_link_libraries(venture_thread_heap_cleanup_tests PRIVATE venture_runtime mimalloc-static doctest::doctest)
  add_test(NAME thread_heap_cleanup COMMAND venture_thread_heap_cleanup_tests)
  set_tests_properties(thread_heap_cleanup PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
  add_test(NAME guest_heap_check COMMAND venture_thread_heap_cleanup_tests "-tc=a block freed again*")
  set_tests_properties(guest_heap_check PROPERTIES TIMEOUT 60 ENVIRONMENT VENTURE_HEAP_CHECK=1)
  add_executable(venture_guest_heap64_tests runtime/guest_heap64_test.cpp)
  target_link_libraries(venture_guest_heap64_tests PRIVATE venture_runtime mimalloc-static doctest::doctest)
  add_test(NAME guest_heap64 COMMAND venture_guest_heap64_tests)
  if(NOT WIN32)
    set_property(TARGET venture_a32_abi_tests PROPERTY POSITION_INDEPENDENT_CODE ON)
    target_link_options(venture_a32_abi_tests PRIVATE -pie)
    set_property(TARGET venture_a32_memory_tests PROPERTY POSITION_INDEPENDENT_CODE ON)
    target_link_options(venture_a32_memory_tests PRIVATE -pie)
    set_property(TARGET venture_thread_heap_cleanup_tests PROPERTY POSITION_INDEPENDENT_CODE ON)
    target_link_options(venture_thread_heap_cleanup_tests PRIVATE -pie)
  endif()
  add_test(NAME a32_abi COMMAND venture_a32_abi_tests)
  # Fatal-signal cases end their process, so each runs alone.
  add_test(NAME a32_debuggerd_fault COMMAND venture_a32_abi_tests
    "--test-case=A32 sigaction reports debuggerd from startup and a fault takes the default action" --no-skip=true)
  add_test(NAME a32_debuggerd_chain COMMAND venture_a32_abi_tests
    "--test-case=A32 crash reporter chaining to debuggerd ends with the default action" --no-skip=true)
  if(TARGET venture_vulkan)
    add_executable(venture_a32_vulkan_feature_tests runtime/a32_memory_main.cpp runtime/vulkan_a32_feature_test.cpp)
    target_link_libraries(venture_a32_vulkan_feature_tests PRIVATE venture_runtime venture_vulkan doctest::doctest)
    if(WIN32)
      target_sources(venture_a32_vulkan_feature_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/runtime/platform/win32/low_memory_startup.cpp")
      target_link_options(venture_a32_vulkan_feature_tests PRIVATE "LINKER:--entry=venture_low_memory_startup")
    else()
      set_property(TARGET venture_a32_vulkan_feature_tests PROPERTY POSITION_INDEPENDENT_CODE ON)
      target_link_options(venture_a32_vulkan_feature_tests PRIVATE -pie)
    endif()
    add_test(NAME a32_vulkan_features COMMAND venture_a32_vulkan_feature_tests)
    # A64 discovery and guest device properties against a simulated host device
    # (gpu_device() replaced).
    add_executable(venture_vulkan_feature_tests test_main.cpp runtime/vulkan_feature_test.cpp)
    target_link_libraries(venture_vulkan_feature_tests PRIVATE venture_runtime venture_vulkan doctest::doctest)
    add_test(NAME vulkan_features COMMAND venture_vulkan_feature_tests)
    add_executable(venture_vulkan_texture_scratch_tests test_main.cpp runtime/vulkan_texture_scratch_test.cpp)
    target_link_libraries(venture_vulkan_texture_scratch_tests PRIVATE venture_runtime venture_vulkan doctest::doctest)
    add_test(NAME vulkan_texture_scratch COMMAND venture_vulkan_texture_scratch_tests)
    add_executable(venture_pipeline_async_tests test_main.cpp runtime/pipeline_async_test.cpp)
    target_link_libraries(venture_pipeline_async_tests PRIVATE venture_runtime venture_gfx doctest::doctest)
    add_test(NAME pipeline_async COMMAND venture_pipeline_async_tests)
    set_tests_properties(pipeline_async PROPERTIES TIMEOUT 60)
    add_executable(venture_vulkan_lazy_tests test_main.cpp runtime/vulkan_lazy_test.cpp)
    target_link_libraries(venture_vulkan_lazy_tests PRIVATE venture_runtime venture_vulkan doctest::doctest)
    add_test(NAME vulkan_lazy COMMAND venture_vulkan_lazy_tests)
    set_tests_properties(vulkan_lazy PROPERTIES TIMEOUT 90)
  endif()
  add_test(NAME a32_memory COMMAND venture_a32_memory_tests)
  add_test(NAME a32_memory_reject_host COMMAND venture_a32_memory_tests --reject-host-writable)
  add_executable(venture_a32_guard_tests test_main.cpp runtime/a32_guard_test.cpp)
  target_link_libraries(venture_a32_guard_tests PRIVATE venture_runtime doctest::doctest)
  if(WIN32)
    target_sources(venture_a32_guard_tests PRIVATE runtime/a32_guard_startup.cpp)
    target_link_libraries(venture_a32_guard_tests PRIVATE psapi)
    target_link_options(venture_a32_guard_tests PRIVATE "LINKER:--entry=venture_guard_test_startup")
  else()
    set_property(TARGET venture_a32_guard_tests PROPERTY POSITION_INDEPENDENT_CODE ON)
    target_link_options(venture_a32_guard_tests PRIVATE -pie)
  endif()
  add_test(NAME a32_memory_occupied_guard COMMAND venture_a32_guard_tests)
  add_executable(venture_a64_arena_release_tests test_main.cpp runtime/a64_arena_release_test.cpp)
  target_link_libraries(venture_a64_arena_release_tests PRIVATE venture_runtime doctest::doctest)
  if(NOT WIN32)
    set_property(TARGET venture_a64_arena_release_tests PROPERTY POSITION_INDEPENDENT_CODE ON)
    target_link_options(venture_a64_arena_release_tests PRIVATE -pie)
  endif()
  add_test(NAME a64_early_arena_release COMMAND venture_a64_arena_release_tests)
  # The portable block cache and background translation exist on the x64
  # backend only (src/runtime/cpu/jit_backend.h, VENTURE_JIT_PORTABLE_BLOCKS).
  if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    add_executable(venture_pretranslate_tests test_main.cpp runtime/pretranslate_test.cpp)
    target_link_libraries(venture_pretranslate_tests PRIVATE venture_runtime doctest::doctest)
    if(NOT WIN32)
      set_property(TARGET venture_pretranslate_tests PROPERTY POSITION_INDEPENDENT_CODE ON)
      target_link_options(venture_pretranslate_tests PRIVATE -pie)
    endif()
    add_test(NAME jit_pretranslate COMMAND ${CMAKE_COMMAND} -E env VENTURE_JIT_PTC_DIR=${CMAKE_CURRENT_BINARY_DIR}/pretranslate-blocks
             ${CMAKE_COMMAND} -E rm -rf ${CMAKE_CURRENT_BINARY_DIR}/pretranslate-blocks)
    add_test(NAME jit_pretranslate_run COMMAND ${CMAKE_COMMAND} -E env VENTURE_JIT_PTC_DIR=${CMAKE_CURRENT_BINARY_DIR}/pretranslate-blocks
             $<TARGET_FILE:venture_pretranslate_tests>)
    set_tests_properties(jit_pretranslate PROPERTIES FIXTURES_SETUP pretranslate_dir LABELS "cpu;jit")
    set_tests_properties(jit_pretranslate_run PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED pretranslate_dir LABELS "cpu;jit")
    # The block cache under concurrent stores, lookups and flushes, from an empty directory.
    add_executable(venture_portable_cache_tests test_main.cpp runtime/portable_cache_test.cpp)
    target_link_libraries(venture_portable_cache_tests PRIVATE venture_runtime doctest::doctest)
    if(NOT WIN32)
      set_property(TARGET venture_portable_cache_tests PROPERTY POSITION_INDEPENDENT_CODE ON)
      target_link_options(venture_portable_cache_tests PRIVATE -pie)
    endif()
    add_test(NAME jit_portable_cache COMMAND ${CMAKE_COMMAND} -E rm -rf ${CMAKE_CURRENT_BINARY_DIR}/portable-cache-blocks)
    add_test(NAME jit_portable_cache_run COMMAND ${CMAKE_COMMAND} -E env VENTURE_JIT_PTC_DIR=${CMAKE_CURRENT_BINARY_DIR}/portable-cache-blocks
             $<TARGET_FILE:venture_portable_cache_tests>)
    set_tests_properties(jit_portable_cache PROPERTIES FIXTURES_SETUP portable_cache_dir LABELS "cpu;jit")
    set_tests_properties(jit_portable_cache_run PROPERTIES TIMEOUT 120 FIXTURES_REQUIRED portable_cache_dir LABELS "cpu;jit")
    # Explored marks across three runs (processes) on one cache directory, in order.
    add_test(NAME jit_portable_cache_marks COMMAND ${CMAKE_COMMAND} -E rm -rf ${CMAKE_CURRENT_BINARY_DIR}/portable-cache-marks)
    set_tests_properties(jit_portable_cache_marks PROPERTIES FIXTURES_SETUP portable_cache_marks_dir LABELS "cpu;jit")
    set(previous jit_portable_cache_marks)
    foreach(step 1 2 3)
      add_test(NAME jit_portable_cache_marks_${step} COMMAND ${CMAKE_COMMAND} -E env VENTURE_JIT_PTC_DIR=${CMAKE_CURRENT_BINARY_DIR}/portable-cache-marks
               $<TARGET_FILE:venture_portable_cache_tests> "--test-case=explored marks ${step}:*" --no-skip=true)
      set_tests_properties(jit_portable_cache_marks_${step} PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED portable_cache_marks_dir DEPENDS ${previous} LABELS "cpu;jit")
      set(previous jit_portable_cache_marks_${step})
    endforeach()
  endif()
endif()

if(TARGET venture_runtime)
  if(WIN32)
    add_library(venture_exit_detach_fixture SHARED runtime/exit_detach_fixture.cpp)
    add_dependencies(venture_tests venture_exit_detach_fixture)
    target_compile_definitions(venture_tests PRIVATE VENTURE_EXIT_DETACH_FIXTURE="$<TARGET_FILE:venture_exit_detach_fixture>")
  endif()
  add_executable(venture_runtime_restart_child runtime/restart_child.cpp)
  target_link_libraries(venture_runtime_restart_child PRIVATE venture_runtime venture_hle venture_audio venture_vulkan)
  add_dependencies(venture_tests venture_runtime_restart_child)
  target_compile_definitions(venture_tests PRIVATE VENTURE_RESTART_CHILD="$<TARGET_FILE:venture_runtime_restart_child>")
  if(WIN32)

    # Two harnesses each retain a 30-second child cap, plus the 10-second
    # acknowledgement probe; the outer guard must allow all three stages.

  endif()

  add_executable(venture_jit_low_lane_test runtime/jit_low_lane_test.cpp)
  target_link_libraries(venture_jit_low_lane_test PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_low_lane_test SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_test(NAME jit_low_lane COMMAND venture_jit_low_lane_test)
  set_tests_properties(jit_low_lane PROPERTIES TIMEOUT 120 COST 2 LABELS "cpu;jit")
  add_executable(venture_jit_fp_to_int_test runtime/jit_fp_to_int_test.cpp)
  target_link_libraries(venture_jit_fp_to_int_test PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_fp_to_int_test SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_test(NAME jit_fp_to_int COMMAND venture_jit_fp_to_int_test)
  set_tests_properties(jit_fp_to_int PROPERTIES TIMEOUT 120 LABELS "cpu;jit")
  add_executable(venture_jit_exclusive_aba_test runtime/jit_exclusive_aba_test.cpp)
  target_link_libraries(venture_jit_exclusive_aba_test PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_exclusive_aba_test SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_test(NAME jit_exclusive_aba COMMAND venture_jit_exclusive_aba_test)
  set_tests_properties(jit_exclusive_aba PROPERTIES TIMEOUT 60 LABELS "cpu;jit")
  add_executable(venture_jit_barrier_test runtime/jit_barrier_test.cpp)
  target_link_libraries(venture_jit_barrier_test PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_barrier_test SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_test(NAME jit_barrier COMMAND venture_jit_barrier_test)
  set_tests_properties(jit_barrier PROPERTIES TIMEOUT 120 LABELS "cpu;jit")
  add_executable(venture_jit_flags_select_test runtime/jit_flags_select_test.cpp)
  target_link_libraries(venture_jit_flags_select_test PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_flags_select_test SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_test(NAME jit_flags_select COMMAND venture_jit_flags_select_test)
  set_tests_properties(jit_flags_select PROPERTIES TIMEOUT 60 LABELS "cpu;jit")
  add_executable(venture_jit_bitfield_test runtime/jit_bitfield_test.cpp)
  target_link_libraries(venture_jit_bitfield_test PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_bitfield_test SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_test(NAME jit_bitfield COMMAND venture_jit_bitfield_test cache)
  add_test(NAME jit_bitfield_uncached COMMAND venture_jit_bitfield_test uncached)
  set_tests_properties(jit_bitfield jit_bitfield_uncached PROPERTIES TIMEOUT 120 COST 1 LABELS "cpu;jit")
  add_executable(venture_jit_scalar_fp_test runtime/jit_scalar_fp_test.cpp)
  target_link_libraries(venture_jit_scalar_fp_test PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_scalar_fp_test SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_test(NAME jit_scalar_fp COMMAND venture_jit_scalar_fp_test)
  set_tests_properties(jit_scalar_fp PROPERTIES TIMEOUT 120 LABELS "cpu;jit")
  add_executable(venture_jit_round_int_test runtime/jit_round_int_test.cpp)
  target_link_libraries(venture_jit_round_int_test PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_round_int_test SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_test(NAME jit_round_int COMMAND venture_jit_round_int_test)
  set_tests_properties(jit_round_int PROPERTIES TIMEOUT 120 LABELS "cpu;jit")
  add_executable(venture_jit_cached_rbx_test runtime/jit_cached_rbx_test.cpp)
  target_link_libraries(venture_jit_cached_rbx_test PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_cached_rbx_test SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_test(NAME jit_cached_rbx COMMAND venture_jit_cached_rbx_test)
  set_tests_properties(jit_cached_rbx PROPERTIES TIMEOUT 60 LABELS "cpu;jit")
  add_executable(venture_jit_cached_volatile_test runtime/jit_cached_volatile_test.cpp)
  target_link_libraries(venture_jit_cached_volatile_test PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_cached_volatile_test SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_test(NAME jit_cached_volatile COMMAND venture_jit_cached_volatile_test)
  set_tests_properties(jit_cached_volatile PROPERTIES TIMEOUT 60 LABELS "cpu;jit")
  add_executable(venture_jit_outlined_atomics_test runtime/jit_outlined_atomics_test.cpp)
  target_link_libraries(venture_jit_outlined_atomics_test PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_outlined_atomics_test SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_test(NAME jit_outlined_atomics COMMAND venture_jit_outlined_atomics_test)
  set_tests_properties(jit_outlined_atomics PROPERTIES TIMEOUT 60 LABELS "cpu;jit")
  if(WIN32)
    # Developer codegen inspection tool; not a test.

  endif()
  add_executable(venture_jit_halt_poll_test runtime/jit_halt_poll_test.cpp)
  target_link_libraries(venture_jit_halt_poll_test PRIVATE dynarmic merry::mcl)
  target_include_directories(venture_jit_halt_poll_test SYSTEM PRIVATE "${Boost_INCLUDE_DIR}")
  add_test(NAME jit_halt_poll COMMAND venture_jit_halt_poll_test)
  set_tests_properties(jit_halt_poll PROPERTIES TIMEOUT 60 LABELS "cpu;jit")

  add_test(NAME jre_modules COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/jre_modules_test.py")

  # Enrollment and wake completion each have a 120-second watchdog; interrupt
  # cleanup has 30 seconds. Keep outer headroom for all three failure stages.

endif()

if(TARGET venture_runtime AND TARGET venture_java)
  # Per-launch passthrough configuration is independent of ELF32 inspection.
  add_executable(venture_passthrough_config_tests test_main.cpp runtime/passthrough_config_test.cpp)
  target_link_libraries(venture_passthrough_config_tests PRIVATE venture_runtime venture_java venture_hle miniz doctest::doctest)
  add_test(NAME passthrough_configuration COMMAND venture_passthrough_config_tests)

  # ELF32 inspection has its own process with the production low arena.
  add_executable(venture_a32_loader_tests test_main.cpp runtime/elf32_loader_test.cpp runtime/loader_lifecycle_test.cpp)
  target_compile_definitions(venture_a32_loader_tests PRIVATE VENTURE_TEST_LOADER_A32)
  if(WIN32)
    target_sources(venture_a32_loader_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/runtime/platform/win32/low_memory_startup.cpp")
    target_link_options(venture_a32_loader_tests PRIVATE "LINKER:--entry=venture_low_memory_startup")
  else()
    target_sources(venture_a32_loader_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/runtime/platform/posix/low_memory_startup.cpp")
  endif()
  target_link_libraries(venture_a32_loader_tests PRIVATE venture_runtime venture_java venture_hle miniz doctest::doctest)
  add_test(NAME venture_a32_loader_tests COMMAND venture_a32_loader_tests)
  # The owned input is read-only. Configure/cache/report output stays in this build.
  set_tests_properties(venture_a32_loader_tests PROPERTIES
    ENVIRONMENT "VENTURE_DATA_DIR=${PROJECT_BINARY_DIR}/a32-inspection-data")
endif()

add_executable(venture_dlc_tests EXCLUDE_FROM_ALL test_main.cpp dlc_test.cpp)
target_link_libraries(venture_dlc_tests PRIVATE venture_common doctest::doctest)
if(WIN32)
  target_link_libraries(venture_dlc_tests PRIVATE ws2_32)
endif()

if(TARGET venture_android)
    if(NOT TARGET Python3::Interpreter)
      find_package(Python3 COMPONENTS Interpreter REQUIRED)
    endif()
    set(VENTURE_ANDROID_FIXTURES "${PROJECT_BINARY_DIR}/android-fixtures")
    add_custom_command(OUTPUT "${VENTURE_ANDROID_FIXTURES}/synthetic.json" "${VENTURE_ANDROID_FIXTURES}/real.json"
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/runtime/android_make_fixtures.py" "${VENTURE_ANDROID_FIXTURES}"
      DEPENDS runtime/android_make_fixtures.py
      VERBATIM)
    add_custom_target(venture_android_fixtures DEPENDS "${VENTURE_ANDROID_FIXTURES}/synthetic.json" "${VENTURE_ANDROID_FIXTURES}/real.json")
    add_dependencies(venture_tests venture_android_fixtures)
    target_sources(venture_tests PRIVATE
      runtime/android_test_support.cpp
      runtime/android_assets_test.cpp
      runtime/android_runtime_test.cpp)
    target_compile_definitions(venture_tests PRIVATE
      VENTURE_ANDROID_FIXTURES="${VENTURE_ANDROID_FIXTURES}"
      VENTURE_ANDROID_IMPORTS="${CMAKE_CURRENT_SOURCE_DIR}/runtime/android_imports.json")
    target_link_libraries(venture_tests PRIVATE venture_android)
endif()

target_sources(venture_tests PRIVATE runtime/ovrplatform_test.cpp runtime/ovrplatform_http_test.cpp
  runtime/ovrplatform_presence_test.cpp runtime/assetfile_test.cpp runtime/horizon_test.cpp
  runtime/ovrplatform_emulated_test.cpp
  # The Android Platform loader's dispatcher, host independent.
  runtime/native_platform_test.cpp ${PROJECT_SOURCE_DIR}/src/android_game/platform/native_platform.cpp
  # The 32-bit loader's call conversion, host independent.
  runtime/native_platform_a32_test.cpp ${PROJECT_SOURCE_DIR}/src/android_game/platform/a32_call.cpp)
target_link_libraries(venture_tests PRIVATE venture_ovrplatform)

target_compile_definitions(venture_tests PRIVATE VENTURE_OVR_PLAN_FIXTURE="${CMAKE_CURRENT_BINARY_DIR}/ovrplatform-plan-test.json")
if(WIN32)
  target_link_libraries(venture_tests PRIVATE ws2_32)
endif()

if(TARGET venture_audio)
  add_executable(venture_media_tests test_main.cpp runtime/media_test.cpp runtime/media_sample.cpp
    runtime/android_test_support.cpp runtime/audio_test_support.cpp)
  target_include_directories(venture_media_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/runtime)
  target_include_directories(venture_media_tests SYSTEM PRIVATE "${VENTURE_FFMPEG_ROOT}/include")
  target_link_libraries(venture_media_tests PRIVATE venture_audio venture_android doctest::doctest)
  if(TARGET venture_native_a64_interpose)
    # AMediaDataSource callbacks execute guest code with Bionic TLS. As in
    # venture-runtime, host signal handlers (including the sampler) need
    # the native engine to restore the host thread pointer on entry.
    target_link_libraries(venture_media_tests PRIVATE venture_native_a64_interpose)
  endif()
  target_compile_definitions(venture_media_tests PRIVATE VENTURE_MEDIA_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/media/tone-aac.mp4")
  target_compile_definitions(venture_media_tests PRIVATE VENTURE_VIDEO_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/media/pattern-h264.mp4")
  target_compile_definitions(venture_media_tests PRIVATE VENTURE_AV_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/media/pattern-av.mp4")
  target_compile_definitions(venture_media_tests PRIVATE VENTURE_VP9_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/media/pattern-vp9.webm")
  target_compile_definitions(venture_media_tests PRIVATE VENTURE_MP3_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/media/tone-mp3.mp3")
  target_compile_definitions(venture_media_tests PRIVATE VENTURE_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/media")
  venture_stage_media(venture_media_tests)
  add_test(NAME media_audio COMMAND venture_media_tests)
  add_test(NAME media_sample COMMAND venture_media_tests "--test-case=media sample*")
  set_tests_properties(media_sample PROPERTIES TIMEOUT 150)
  add_executable(venture_a32_media_tests runtime/a32_memory_main.cpp runtime/a32_media_test.cpp)
  target_include_directories(venture_a32_media_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/runtime)
  target_link_libraries(venture_a32_media_tests PRIVATE venture_audio venture_android doctest::doctest)
  target_compile_definitions(venture_a32_media_tests PRIVATE VENTURE_MEDIA_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/media/tone-aac.mp4")
  if(NOT WIN32)
    set_property(TARGET venture_a32_media_tests PROPERTY POSITION_INDEPENDENT_CODE ON)
    target_link_options(venture_a32_media_tests PRIVATE -pie)
  endif()
  venture_stage_media(venture_a32_media_tests)
  add_test(NAME a32_media COMMAND venture_a32_media_tests)
  set_tests_properties(a32_media PROPERTIES TIMEOUT 300)
  add_test(NAME media_missing_library COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/media_missing_library_test.py" "$<TARGET_FILE:venture_media_tests>")
  add_test(NAME media_capture_source COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/media_capture_test.py" "$<TARGET_FILE:venture_media_tests>")
  set_tests_properties(media_audio PROPERTIES TIMEOUT 300)
  foreach(kind IN ITEMS audio audio_render)
    add_executable(venture_${kind}_tests test_main.cpp runtime/audio_test_support.cpp runtime/${kind}_test.cpp)
    target_include_directories(venture_${kind}_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/runtime)
    target_link_libraries(venture_${kind}_tests PRIVATE venture_audio venture_runtime doctest::doctest)
    add_test(NAME venture_${kind}_tests COMMAND venture_${kind}_tests)
  endforeach()
  # The PC output's copy of the headset mix, with fake devices in simulated time.
  add_executable(venture_output_mirror_tests test_main.cpp runtime/output_mirror_test.cpp)
  target_link_libraries(venture_output_mirror_tests PRIVATE venture_audio doctest::doctest)
  add_test(NAME output_mirror COMMAND venture_output_mirror_tests)
  add_executable(venture_audio_teardown_child runtime/audio_teardown_child.cpp)
  target_link_libraries(venture_audio_teardown_child PRIVATE venture_audio venture_runtime)
  add_test(NAME audio_static_teardown COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/audio_teardown_test.py" "$<TARGET_FILE:venture_audio_teardown_child>")
  set_tests_properties(audio_static_teardown PROPERTIES TIMEOUT 65)
endif()

if(TARGET venture_java)
  set(media_java_classes "${CMAKE_CURRENT_BINARY_DIR}/media-java-classes")
  add_custom_command(OUTPUT "${media_java_classes}/MediaFlow.class"
    COMMAND "${VENTURE_HOST_JAVA_HOME}/bin/javac${VENTURE_HOST_JAVA_SUFFIX}" -encoding UTF-8 --release 21 -cp "${VENTURE_FRAMEWORK_JAR}"
      -d "${media_java_classes}" "${CMAKE_CURRENT_SOURCE_DIR}/java/MediaFlow.java"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/java/MediaFlow.java" venture-framework VERBATIM)
  add_custom_target(venture_media_java_fixture DEPENDS "${media_java_classes}/MediaFlow.class")
  add_executable(venture_media_java_tests test_main.cpp runtime/media_java_test.cpp runtime/android_test_support.cpp)
  target_include_directories(venture_media_java_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/runtime)
  target_link_libraries(venture_media_java_tests PRIVATE venture_java_framework doctest::doctest)
  if(TARGET venture_native_a64_interpose)
    target_link_libraries(venture_media_java_tests PRIVATE venture_native_a64_interpose)
  endif()
  target_compile_definitions(venture_media_java_tests PRIVATE
    VENTURE_TEST_JAVA_HOME="${VENTURE_JAVA_HOME}" VENTURE_TEST_FRAMEWORK_JAR="${VENTURE_FRAMEWORK_JAR}"
    VENTURE_MEDIA_JAVA_CLASSES="${media_java_classes}" VENTURE_MEDIA_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/media/tone-aac.mp4")
  target_compile_definitions(venture_media_java_tests PRIVATE VENTURE_VIDEO_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/media/pattern-h264.mp4")
  add_dependencies(venture_media_java_tests venture_media_java_fixture)
  venture_stage_media(venture_media_java_tests)
  add_test(NAME media_java COMMAND venture_media_java_tests)
  set_tests_properties(media_java PROPERTIES TIMEOUT 300)
  target_sources(venture_tests PRIVATE runtime/java_abi_test.cpp runtime/java_elf_test.cpp)
  target_compile_definitions(venture_tests PRIVATE VENTURE_TEST_NATIVE_FIXTURES="${PROJECT_SOURCE_DIR}/build/java-native-fixtures")
  target_link_libraries(venture_tests PRIVATE venture_java)
  add_executable(venture_java_tests test_main.cpp runtime/java_test_support.cpp runtime/java_jni_test.cpp)
  target_include_directories(venture_java_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/runtime)
  target_link_libraries(venture_java_tests PRIVATE venture_java venture_android venture_hle doctest::doctest)
  target_compile_definitions(venture_java_tests PRIVATE
    VENTURE_TEST_JAVA_HOME="${VENTURE_JAVA_HOME}" VENTURE_TEST_BRIDGE_JAR="${VENTURE_JAVA_BRIDGE_JAR}"
    VENTURE_TEST_JVM_AGENT="$<TARGET_FILE:venture_jvmti_agent>"
    VENTURE_TEST_JAVA_CLASSES="${CMAKE_CURRENT_BINARY_DIR}/java-classes")
  add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/java-classes/BridgeFixture.class"
    COMMAND "${VENTURE_HOST_JAVA_HOME}/bin/javac${VENTURE_HOST_JAVA_SUFFIX}" -encoding UTF-8 -d "${CMAKE_CURRENT_BINARY_DIR}/java-classes"
      "${CMAKE_CURRENT_SOURCE_DIR}/runtime/java_fixture/BridgeFixture.java"
      "${CMAKE_CURRENT_SOURCE_DIR}/runtime/java_fixture/ExportFixture.java"
      "${CMAKE_CURRENT_SOURCE_DIR}/runtime/java_fixture/DependencyFixture.java"
      "${CMAKE_CURRENT_SOURCE_DIR}/runtime/java_fixture/A32Fields.java"
    DEPENDS runtime/java_fixture/BridgeFixture.java runtime/java_fixture/ExportFixture.java runtime/java_fixture/DependencyFixture.java runtime/java_fixture/A32Fields.java VERBATIM)
  add_custom_target(venture_java_fixture DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/java-classes/BridgeFixture.class")
  add_dependencies(venture_java_tests venture_java_fixture)
  add_dependencies(venture_java_tests venture_jvmti_agent)
  add_test(NAME venture_java_tests COMMAND venture_java_tests)
  add_executable(venture_java_framework_startup_tests runtime/java_framework_startup_test.cpp)
  target_link_libraries(venture_java_framework_startup_tests PRIVATE venture_java venture_hle)
  target_compile_definitions(venture_java_framework_startup_tests PRIVATE
    VENTURE_TEST_JAVA_HOME="${VENTURE_JAVA_HOME}" VENTURE_TEST_BRIDGE_JAR="${VENTURE_JAVA_BRIDGE_JAR}"
    VENTURE_TEST_FRAMEWORK_JAR="${VENTURE_FRAMEWORK_JAR}"
    VENTURE_TEST_JVM_AGENT="$<TARGET_FILE:venture_jvmti_agent>")
  add_dependencies(venture_java_framework_startup_tests venture-framework venture_jvmti_agent)
  add_test(NAME java_framework_startup COMMAND venture_java_framework_startup_tests)
  set_tests_properties(java_framework_startup PROPERTIES TIMEOUT 60)
  set_tests_properties(venture_java_tests PROPERTIES ENVIRONMENT "VENTURE_JVM_DIAGNOSTICS=1")
  add_executable(venture_a32_java_tests runtime/a32_memory_main.cpp runtime/java_a32_test.cpp)
  target_include_directories(venture_a32_java_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/runtime)
  target_link_libraries(venture_a32_java_tests PRIVATE venture_java venture_android venture_hle doctest::doctest)
  target_compile_definitions(venture_a32_java_tests PRIVATE
    VENTURE_TEST_JAVA_HOME="${VENTURE_JAVA_HOME}" VENTURE_TEST_BRIDGE_JAR="${VENTURE_JAVA_BRIDGE_JAR}"
    VENTURE_TEST_JVM_AGENT="$<TARGET_FILE:venture_jvmti_agent>"
    VENTURE_TEST_JAVA_CLASSES="${CMAKE_CURRENT_BINARY_DIR}/java-classes"
    VENTURE_ANDROID_FIXTURES="${VENTURE_ANDROID_FIXTURES}")
  add_dependencies(venture_a32_java_tests venture_java_fixture venture_android_fixtures)
  add_dependencies(venture_a32_java_tests venture_jvmti_agent)
  if(NOT WIN32)
    set_property(TARGET venture_a32_java_tests PROPERTY POSITION_INDEPENDENT_CODE ON)
    target_link_options(venture_a32_java_tests PRIVATE -pie)
  endif()
  add_test(NAME venture_a32_java_tests COMMAND venture_a32_java_tests)
  # Real freestanding guest code exercises dlsym and the returned VM tables.
  # Clang can produce these small ELF fixtures without an Android sysroot.
  find_program(VENTURE_JNI_FIXTURE_CLANG NAMES clang
    HINTS "${PROJECT_SOURCE_DIR}/.deps/llvm-mingw/bin")
  find_program(VENTURE_JNI_FIXTURE_LLD NAMES ld.lld
    HINTS "${PROJECT_SOURCE_DIR}/.deps/llvm-mingw/bin")
  if(VENTURE_JNI_FIXTURE_CLANG AND VENTURE_JNI_FIXTURE_LLD)
    foreach(abi IN ITEMS a64 a32)
      if(abi STREQUAL "a64")
        set(triple aarch64-linux-android23)
        set(test_target venture_java_tests)
      else()
        set(triple armv7a-linux-androideabi23)
        set(test_target venture_a32_java_tests)
      endif()
      set(fixture "${CMAKE_CURRENT_BINARY_DIR}/libvtest_jni_invocation_${abi}.so")
      add_custom_command(OUTPUT "${fixture}"
        COMMAND "${VENTURE_JNI_FIXTURE_CLANG}" --target=${triple} -O2 -fPIC
          -fno-stack-protector -nostdlib -shared -fuse-ld=${VENTURE_JNI_FIXTURE_LLD} -Wl,--hash-style=sysv
          "${CMAKE_CURRENT_SOURCE_DIR}/guest/jni_invocation.c" -o "${fixture}"
        DEPENDS guest/jni_invocation.c VERBATIM)
      add_custom_target(venture_jni_invocation_${abi} DEPENDS "${fixture}")
      add_dependencies(${test_target} venture_jni_invocation_${abi})
      target_compile_definitions(${test_target} PRIVATE VENTURE_TEST_JNI_INVOCATION_FIXTURE="${fixture}")
    endforeach()
  endif()
  add_executable(venture_java_conversion_probe runtime/java_conversion_probe.cpp)
  target_link_libraries(venture_java_conversion_probe PRIVATE venture_java)
  if(NOT TARGET Python3::Interpreter)
    find_package(Python3 COMPONENTS Interpreter QUIET)
  endif()
  if(Python3_Interpreter_FOUND)
    add_test(NAME venture_unicode_paths COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/runtime/unicode_paths_test.py")
    set_tests_properties(venture_unicode_paths PROPERTIES ENVIRONMENT "VENTURE_CONVERSION_PROBE=$<TARGET_FILE:venture_java_conversion_probe>" TIMEOUT 300)
    add_test(NAME venture_java_conversion COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/runtime/java_conversion_test.py")
    set_tests_properties(venture_java_conversion PROPERTIES ENVIRONMENT "VENTURE_CONVERSION_PROBE=$<TARGET_FILE:venture_java_conversion_probe>")
    add_test(NAME venture_java_relocation COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/runtime/java_relocation_test.py"
      --runtime "$<TARGET_FILE:venture-runtime>" --cc "${CMAKE_C_COMPILER}"
      --bridge-fallback "${VENTURE_JAVA_BRIDGE_JAR}")
    # Locks the build JARs exclusively to prove the copy never reads them.
    set_tests_properties(venture_java_relocation PROPERTIES TIMEOUT 1900 RUN_SERIAL TRUE)
    # A 2D app's windows stop with its activity, so the OS quit completes.
    get_property(venture_test_android_jar GLOBAL PROPERTY VENTURE_LAYOUTLIB_ANDROID_JAR)
    get_property(venture_test_build_tools GLOBAL PROPERTY VENTURE_LAYOUTLIB_BUILD_TOOLS)
    if(VENTURE_LAYOUTLIB AND venture_test_android_jar)
      add_test(NAME venture_panel_lifecycle COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/runtime/panel_lifecycle_test.py"
        --runtime "$<TARGET_FILE:venture-runtime>" --java-home "${VENTURE_JAVA_HOME}"
        --build-tools "${venture_test_build_tools}" --android-jar "${venture_test_android_jar}"
        --cc "${CMAKE_C_COMPILER}")
      set_tests_properties(venture_panel_lifecycle PROPERTIES TIMEOUT 600)
      # A Java-only 2D app starts on the primary ABI without a headset.
      add_test(NAME venture_panel_java_only COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/runtime/panel_java_only_test.py"
        --runtime "$<TARGET_FILE:venture-runtime>" --java-home "${VENTURE_JAVA_HOME}"
        --build-tools "${venture_test_build_tools}" --android-jar "${venture_test_android_jar}")
      set_tests_properties(venture_panel_java_only PROPERTIES TIMEOUT 600)
      # A 2D app's panel in the headset: Venture's own session, the laser, the
      # system keyboard, a runtime that appears later and both quits.
      add_test(NAME venture_panel_headset COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/runtime/panel_headset_test.py"
        --runtime "$<TARGET_FILE:venture-runtime>" --java-home "${VENTURE_JAVA_HOME}"
        --build-tools "${venture_test_build_tools}" --android-jar "${venture_test_android_jar}")
      set_tests_properties(venture_panel_headset PROPERTIES TIMEOUT 900)
    endif()
    # A first launch's one-time work done before the launch (venture-runtime --prepare).
    set(prepare_options)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
      list(APPEND prepare_options --no-portable-blocks)
    endif()
    add_test(NAME venture_first_launch_prepare COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/runtime/first_launch_prepare_test.py" ${prepare_options}
      --runtime "$<TARGET_FILE:venture-runtime>" --cc "${CMAKE_C_COMPILER}")
    set_tests_properties(venture_first_launch_prepare PROPERTIES TIMEOUT 600 LABELS "cpu;jit")
  endif()
endif()

if(TARGET venture_gfx)

  add_executable(venture_a32_gfx_tests runtime/a32_memory_main.cpp runtime/gfx_a32_test.cpp)
  target_include_directories(venture_a32_gfx_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/runtime)
  target_link_libraries(venture_a32_gfx_tests PRIVATE venture_gfx venture_hle doctest::doctest)
  if(NOT WIN32)
    set_property(TARGET venture_a32_gfx_tests PROPERTY POSITION_INDEPENDENT_CODE ON)
    target_link_options(venture_a32_gfx_tests PRIVATE -pie)
  endif()
  add_test(NAME a32_gfx COMMAND venture_a32_gfx_tests)
target_sources(venture_tests PRIVATE runtime/gfx_test_support.cpp runtime/gfx_test.cpp runtime/blob_cache_test.cpp )
  target_link_libraries(venture_tests PRIVATE venture_gfx venture_android zlibstatic)
  target_include_directories(venture_tests PRIVATE ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})
endif()

if(TARGET venture_vulkan)
  include(${PROJECT_SOURCE_DIR}/src/runtime/hle/vulkan/tests.cmake)
endif()
add_subdirectory(java)
if(TARGET venture_java_framework)
  if(TARGET venture_gfx AND TARGET venture_vulkan)
    add_executable(venture_java_graphics_tests test_main.cpp runtime/java_graphics_test.cpp)
    target_link_libraries(venture_java_graphics_tests PRIVATE venture_java_framework venture_gfx venture_vulkan venture_hle doctest::doctest)
    target_compile_definitions(venture_java_graphics_tests PRIVATE
      VENTURE_TEST_JAVA_HOME="${VENTURE_JAVA_HOME}" VENTURE_TEST_FRAMEWORK_JAR="${VENTURE_FRAMEWORK_JAR}"
      VENTURE_TEST_JAVA_CLASSES="${CMAKE_CURRENT_BINARY_DIR}/java/classes"
      VENTURE_TEST_MOCK_XR="${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json")
    add_dependencies(venture_java_graphics_tests venture_framework_tests venture_mock_openxr_runtime)
    add_test(NAME java_graphics COMMAND venture_java_graphics_tests)
    # The mock host remembers its display rate in the data dir: keep it out of the user profile.
    # Both start HotSpot. Under a loaded parallel suite JVM startup alone has taken over 60 s
    # (siblings ran 40-300x slower), so the limits leave the same headroom as the other JVM tests.
    set_tests_properties(java_graphics PROPERTIES TIMEOUT 300 ENVIRONMENT "VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-test-data")
    add_test(NAME java_graphics_inputs COMMAND venture_java_graphics_tests)
    set_tests_properties(java_graphics_inputs PROPERTIES TIMEOUT 300 ENVIRONMENT "VENTURE_TEST_EGL_INPUTS_ONLY=1;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-test-data")
  endif()
  add_executable(venture_framework_native_tests test_main.cpp runtime/framework_native_test.cpp
    ${PROJECT_SOURCE_DIR}/src/runtime/core/device_identity.cpp
    ${PROJECT_SOURCE_DIR}/src/runtime/java/natives/framework_natives.cpp
    ${PROJECT_SOURCE_DIR}/src/runtime/java/natives/path_bridge.cpp)
  target_include_directories(venture_framework_native_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime ${VENTURE_JAVA_HOME}/include)
  if(WIN32)
    target_include_directories(venture_framework_native_tests PRIVATE ${VENTURE_JAVA_HOME}/include/win32)
  else()
    target_include_directories(venture_framework_native_tests PRIVATE ${VENTURE_JAVA_HOME}/include/linux)
  endif()
  target_link_libraries(venture_framework_native_tests PRIVATE venture_common doctest::doctest)
  add_test(NAME framework_native COMMAND venture_framework_native_tests)
  add_executable(venture_framework_runtime_tests test_main.cpp runtime/framework_runtime_test.cpp)
  target_link_libraries(venture_framework_runtime_tests PRIVATE venture_java_framework venture_hle doctest::doctest)
  target_compile_definitions(venture_framework_runtime_tests PRIVATE
    VENTURE_TEST_JAVA_HOME="${VENTURE_JAVA_HOME}" VENTURE_TEST_FRAMEWORK_JAR="${VENTURE_FRAMEWORK_JAR}")
  if(TARGET venture_android_fixtures)
    target_compile_definitions(venture_framework_runtime_tests PRIVATE VENTURE_ANDROID_FIXTURES="${VENTURE_ANDROID_FIXTURES}")
    add_dependencies(venture_framework_runtime_tests venture_android_fixtures)
  endif()
  add_test(NAME framework_runtime COMMAND venture_framework_runtime_tests)
  add_executable(venture_menu_quit_tests test_main.cpp runtime/menu_quit_test.cpp)
  target_link_libraries(venture_menu_quit_tests PRIVATE venture_java_framework venture_hle zlibstatic doctest::doctest)
  target_include_directories(venture_menu_quit_tests PRIVATE ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})
  target_compile_definitions(venture_menu_quit_tests PRIVATE
    VENTURE_TEST_JAVA_HOME="${VENTURE_JAVA_HOME}" VENTURE_TEST_FRAMEWORK_JAR="${VENTURE_FRAMEWORK_JAR}"
    VENTURE_TEST_JAVA_CLASSES="${CMAKE_CURRENT_BINARY_DIR}/java/classes")
  add_dependencies(venture_menu_quit_tests venture_framework_tests)

  # Existing data-safety quit guard; developer menu suites remain removed.
  add_test(NAME menu_quit_barriers COMMAND venture_menu_quit_tests)
  set_tests_properties(menu_quit_barriers PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
  add_executable(venture_framework_sqlite_tests test_main.cpp runtime/framework_sqlite_test.cpp)
  target_link_libraries(venture_framework_sqlite_tests PRIVATE venture_java_framework venture_hle doctest::doctest)
  target_compile_definitions(venture_framework_sqlite_tests PRIVATE VENTURE_TEST_JAVA_HOME="${VENTURE_JAVA_HOME}"
    VENTURE_TEST_FRAMEWORK_JAR="${VENTURE_FRAMEWORK_JAR}" VENTURE_TEST_JAVA_CLASSES="${CMAKE_CURRENT_BINARY_DIR}/java/classes")
  add_dependencies(venture_framework_sqlite_tests venture_framework_tests)
  add_test(NAME framework_sqlite COMMAND venture_framework_sqlite_tests)
endif()
if(TARGET venture_xr)
  add_executable(venture_a32_xr_tests runtime/a32_memory_main.cpp runtime/a32_xr_test.cpp)
  target_link_libraries(venture_a32_xr_tests PRIVATE venture_xr venture_audio venture_ovrplatform venture_mock_openxr_runtime doctest::doctest)
  if(NOT WIN32)
    set_property(TARGET venture_a32_xr_tests PROPERTY POSITION_INDEPENDENT_CODE ON)
    target_link_options(venture_a32_xr_tests PRIVATE -pie)
  endif()
  add_test(NAME a32_xr COMMAND venture_a32_xr_tests)
  set_tests_properties(a32_xr PROPERTIES ENVIRONMENT "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-test-data")
  target_link_libraries(venture_tests PRIVATE venture_xr)
add_executable(venture_xr_tests test_main.cpp  runtime/xr_test.cpp runtime/xr_vrapi_test.cpp runtime/xr_controls_test.cpp
     mock_openxr_runtime/input_timeline.cpp runtime/xr_android_surface_test.cpp
     runtime/xr_color_space_test.cpp runtime/xr_call_trace_test.cpp runtime/xr_passthrough_test.cpp
     runtime/xr_vulkan_layers_test.cpp runtime/xr_api_layers_test.cpp runtime/xr_keyboard_test.cpp
     runtime/xr_zero_copy_test.cpp runtime/xr_panel_window_test.cpp runtime/xr_stats_overlay_test.cpp
     runtime/xr_gamepads_test.cpp runtime/xr_clock_offset_test.cpp)
  target_link_libraries(venture_xr_tests PRIVATE venture_java_framework SDL3::SDL3-static)
  target_compile_definitions(venture_xr_tests PRIVATE
    VENTURE_TEST_JAVA_HOME="${VENTURE_JAVA_HOME}" VENTURE_TEST_FRAMEWORK_JAR="${VENTURE_FRAMEWORK_JAR}")
  target_include_directories(venture_xr_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/runtime)
  add_test(NAME xr_call_observer COMMAND venture_xr_tests "--test-case=XR call*")
  set_tests_properties(xr_call_observer PROPERTIES ENVIRONMENT "VENTURE_TRACE_XR_FRAMES=1;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-call-observer-data" TIMEOUT 30)
  add_test(NAME venture_xr_tests COMMAND venture_xr_tests)
  add_subdirectory(passthrough)
  add_subdirectory(passthrough_source_transport)
  if(WIN32)
    add_subdirectory(openvr_camera_fault)
  endif()
  # Run wall-clock pacing assertions before long CPU/compile work accumulates.
  set_tests_properties(venture_xr_tests PROPERTIES COST 2000 RUN_SERIAL TRUE)

  add_test(NAME vrapi_vulkan_process_exit COMMAND venture_xr_tests
    "--test-case=VrApi Vulkan process exit with live images" --no-skip=true)
  add_test(NAME vrapi_vulkan_destroyed_device_exit COMMAND venture_xr_tests
    "--test-case=VrApi Vulkan process exit after the game destroyed its device" --no-skip=true)
  target_link_libraries(venture_xr_tests PRIVATE venture_xr venture_mock_openxr_runtime venture_xr_capture zlibstatic doctest::doctest nlohmann_json::nlohmann_json)
  set_tests_properties(${venture_test_partitions} venture_xr_tests vrapi_vulkan_process_exit vrapi_vulkan_destroyed_device_exit PROPERTIES ENVIRONMENT "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-test-data")
  # Real-device Vulkan tests pick their GPU through the XR runtime: use the mock, not
  # whatever runtime (and headset driver) this machine has active.
  foreach(test vulkan_lazy vulkan_terminal_allocator)
    if(TEST ${test})
      set_tests_properties(${test} PROPERTIES ENVIRONMENT "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-${test}-data")
    endif()
  endforeach()
  # Meta's OpenXR loader as guest code, from VENTURE_TEST_META_XR_LOADER (it cannot live in
  # this repository); skipped without it. Its own process: it configures the framework's
  # one application.
  add_executable(venture_meta_xr_loader_tests test_main.cpp runtime/xr_meta_loader_test.cpp)
  target_link_libraries(venture_meta_xr_loader_tests PRIVATE venture_java_framework venture_xr venture_mock_openxr_runtime
    miniz doctest::doctest)
  target_compile_definitions(venture_meta_xr_loader_tests PRIVATE
    VENTURE_TEST_JAVA_HOME="${VENTURE_JAVA_HOME}" VENTURE_TEST_FRAMEWORK_JAR="${VENTURE_FRAMEWORK_JAR}")
  add_test(NAME xr_meta_loader COMMAND venture_meta_xr_loader_tests)
  set_tests_properties(xr_meta_loader PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "skipped: VENTURE_TEST_META_XR_LOADER"
    ENVIRONMENT "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-meta-loader-data")
  # A runtime that numbers each handle type from 1 (VDXR): the instance and session share a value.
  add_test(NAME xr_typed_handles COMMAND venture_xr_tests
    "--test-case=XR guest lifecycle and real Vulkan swapchain through mock loader")
  set_tests_properties(xr_typed_handles PROPERTIES ENVIRONMENT "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-typed-handles-data;VENTURE_MOCK_TYPED_HANDLES=1")
  # The same runtime: a game's destroyed space shares its value with the game's menu action.
  add_test(NAME xr_typed_handles_menu COMMAND venture_xr_tests
    "--test-case=An OpenXR game that also binds both stick clicks gets its Quest menu from the menu button and both stick clicks")
  set_tests_properties(xr_typed_handles_menu PROPERTIES ENVIRONMENT "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-typed-handles-menu-data;VENTURE_MOCK_TYPED_HANDLES=1")
  # A runtime that lists legacy XR_KHR_vulkan_enable requirements and does not add them to the
  # enable2 shared device (the Oculus PC runtime). One name every Vulkan lacks, so it is skipped.
  add_test(NAME xr_vulkan_legacy_requirements COMMAND venture_xr_tests
    "--test-case=XR shared Vulkan device enables the runtime's legacy enable requirements")
  set_tests_properties(xr_vulkan_legacy_requirements PROPERTIES ENVIRONMENT
    "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-legacy-requirements-data;VENTURE_MOCK_VULKAN_INSTANCE_EXTENSIONS=VK_KHR_external_fence_capabilities VK_KHR_external_semaphore_capabilities VK_KHR_external_memory_capabilities VK_VENTURE_absent_instance;VENTURE_MOCK_VULKAN_DEVICE_EXTENSIONS=VK_KHR_external_fence VK_KHR_external_fence_win32 VK_KHR_external_fence_fd VK_KHR_external_semaphore_win32 VK_KHR_win32_keyed_mutex VK_KHR_external_memory_win32 VK_VENTURE_absent_device")
  add_test(NAME xr_vulkan_device_refused COMMAND venture_xr_tests
    "--test-case=XR shared Vulkan device enables the runtime's legacy enable requirements")
  set_tests_properties(xr_vulkan_device_refused PROPERTIES ENVIRONMENT
    "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-device-refused-data;VENTURE_MOCK_REFUSE_SHARED_DEVICE=1;VENTURE_MOCK_VULKAN_INSTANCE_EXTENSIONS=VK_KHR_external_memory_capabilities;VENTURE_MOCK_VULKAN_DEVICE_EXTENSIONS=VK_KHR_external_memory")
  foreach(refusal runtime driver)
    add_test(NAME xr_vulkan_device_refused_${refusal} COMMAND venture_xr_tests
      "--test-case=XR shared Vulkan device enables the runtime's legacy enable requirements")
    set_tests_properties(xr_vulkan_device_refused_${refusal} PROPERTIES ENVIRONMENT
      "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-device-refused-${refusal}-data;VENTURE_MOCK_REFUSE_SHARED_DEVICE=${refusal};VENTURE_VK_QUEUE_PRIORITY=high;VENTURE_MOCK_VULKAN_INSTANCE_EXTENSIONS=VK_KHR_external_memory_capabilities;VENTURE_MOCK_VULKAN_DEVICE_EXTENSIONS=VK_KHR_external_memory")
  endforeach()
  # A runtime that leaves untracked velocities undefined (NaN): the guest must see zeros.
  add_test(NAME xr_no_velocity COMMAND venture_xr_tests
    "--test-case=XR guest lifecycle and real Vulkan swapchain through mock loader")
  set_tests_properties(xr_no_velocity PROPERTIES ENVIRONMENT "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-no-velocity-data;VENTURE_MOCK_NO_VELOCITY=1")
  # Implicit OpenXR API layers: a pass-through layer that works, and broken
  # registrations around it (xr/openxr_layers.h). The test remaps the loader's
  # registry keys (Windows) or XDG dirs for its own process only.
  add_library(venture_test_xr_layer SHARED xr_test_layer/layer.cpp)
  target_link_libraries(venture_test_xr_layer PRIVATE OpenXR::headers)
  add_dependencies(venture_xr_tests venture_test_xr_layer)
  target_compile_definitions(venture_xr_tests PRIVATE VENTURE_TEST_XR_LAYER="$<TARGET_FILE:venture_test_xr_layer>")
  foreach(working 0 1 2 3)
    set(layers_off "")
    if(working EQUAL 3)
      set(layers_off ";VENTURE_OPENXR_LAYERS_OFF=XR_APILAYER_VENTURE_test_working")
    endif()
    add_test(NAME xr_api_layer_skip_${working} COMMAND venture_xr_tests
      "--test-case=The host OpenXR instance leaves out only the implicit layers that fail to load" --no-skip=true)
    set_tests_properties(xr_api_layer_skip_${working} PROPERTIES TIMEOUT 60 ENVIRONMENT
      "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-api-layer-${working}-data;VENTURE_TEST_XR_WORKING_LAYER=${working}${layers_off}")
  endforeach()
  add_test(NAME xr_no_hmd COMMAND venture_xr_probe)
  set_tests_properties(xr_no_hmd PROPERTIES
    ENVIRONMENT "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/xr-no-hmd-data;VENTURE_MOCK_NO_HMD=1"
    PASS_REGULAR_EXPRESSION "HMD available: 0 .*Error: Venture Mock OpenXR reports no headset")
  add_test(NAME xr_missing_runtime COMMAND venture_xr_probe)

  set_tests_properties(xr_missing_runtime PROPERTIES
    ENVIRONMENT "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/nonexistent_runtime.json"
    PASS_REGULAR_EXPRESSION "HMD available: 0 .*Error: Your configured OpenXR runtime is unavailable\\."
    # Below the 30 s headset wait, so it still proves a missing runtime fails without
    # waiting, but above the 5 s a loaded machine can take just to start the probe.
    TIMEOUT 20)
  if(NOT TARGET Python3::Interpreter)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
  endif()
  FetchContent_GetProperties(openxr_sdk SOURCE_DIR venture_xr_sdk_root)
  add_test(NAME xr_codegen COMMAND ${Python3_EXECUTABLE}
    ${PROJECT_SOURCE_DIR}/tools/codegen/xr_generate.py
    --registry ${venture_xr_sdk_root}/specification/registry/xr.xml --check)
endif()

if(TARGET venture-runtime)
  if(WIN32)

target_sources(venture_tests PRIVATE )

  endif()
  # The headset check's host lines (runtime/host_check.h) against the mock OpenXR runtime.
  if(TARGET venture_mock_openxr_runtime)
    add_test(NAME runtime_host_check COMMAND venture-runtime --host-check)
    set_tests_properties(runtime_host_check PROPERTIES
      ENVIRONMENT "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json"
      PASS_REGULAR_EXPRESSION "CPU engine for A64 games: [a-z0-9-]+ \\([^\n]+\\)\nCPU engine for A32 games: [^\n]+\nGLES: ANGLE on Vulkan\nOpenXR runtime manifest \\(XR_RUNTIME_JSON\\): [^\n]+\nOpenXR: [^\n]+, accepts version 1\\.[01]\nHeadset: [^\n]+\nOpenXR extensions \\([1-9]"
      TIMEOUT 60)
    # The debug report's passive check names the manifest and never loads the
    # runtime: no runtime name, headset or extension list.
    add_test(NAME runtime_host_check_passive COMMAND venture-runtime --host-check-passive)
    set_tests_properties(runtime_host_check_passive PROPERTIES
      ENVIRONMENT "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json"
      PASS_REGULAR_EXPRESSION "GLES: ANGLE on Vulkan\nOpenXR runtime manifest \\(XR_RUNTIME_JSON\\): [^\n]+\nOpenXR: runtime not queried "
      FAIL_REGULAR_EXPRESSION "Headset:|OpenXR extensions|accepts version"
      TIMEOUT 60)
  endif()
endif()

set_tests_properties(venture_tests PROPERTIES RESOURCE_LOCK venture_libc_fixtures RUN_SERIAL TRUE)
set_tests_properties(venture_tests_vulkan PROPERTIES RESOURCE_LOCK venture_vulkan_captures)

# Each process gets its own data and OS temp roots, including inherited children.
# Keep OS temp roots short: path tests first create ordinary directory prefixes
# before exercising the long-path-aware publication functions.
if(WIN32)
  file(TO_CMAKE_PATH "$ENV{TEMP}" venture_test_temp_base)
else()
  set(venture_test_temp_base "$ENV{TMPDIR}")
  if(NOT venture_test_temp_base)
    set(venture_test_temp_base /tmp)
  endif()
endif()
string(SHA256 venture_test_build_key "${CMAKE_BINARY_DIR}")
string(SUBSTRING "${venture_test_build_key}" 0 6 venture_test_build_key)
set(venture_test_partition_index 0)
foreach(test IN LISTS venture_test_partitions)
  math(EXPR venture_test_partition_index "${venture_test_partition_index} + 1")
  set(root "${CMAKE_CURRENT_BINARY_DIR}/partition-data/${test}")
  set(temp "${venture_test_temp_base}/vct-${venture_test_build_key}-${venture_test_partition_index}")
  file(MAKE_DIRECTORY "${temp}" "${root}/local")
  set_property(TEST ${test} APPEND PROPERTY ENVIRONMENT
    "VENTURE_DATA_DIR=${root}/data" "LOCALAPPDATA=${root}/local"
    "TEMP=${temp}" "TMP=${temp}" "TMPDIR=${temp}")
endforeach()
set_property(TEST venture_tests_jit_cache_alloc_checks APPEND PROPERTY ENVIRONMENT "VENTURE_JIT_CHECK_ALLOC_SCOPE=1")

# Public Android API 32 constants: pure JVM reflection, no game or OpenXR calls.
if(TARGET venture-framework)
  set(manifest_api_classes "${CMAKE_CURRENT_BINARY_DIR}/manifest-api-classes")
  add_custom_command(OUTPUT "${manifest_api_classes}/ManifestApiFixture.class"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${manifest_api_classes}"
    COMMAND "${VENTURE_HOST_JAVA_HOME}/bin/javac${VENTURE_HOST_JAVA_SUFFIX}" -encoding UTF-8 -d "${manifest_api_classes}"
      "${CMAKE_CURRENT_SOURCE_DIR}/java/ManifestApiFixture.java"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/java/ManifestApiFixture.java"
    VERBATIM)
  add_custom_target(venture_manifest_api_fixture ALL DEPENDS "${manifest_api_classes}/ManifestApiFixture.class")
  add_dependencies(venture_manifest_api_fixture venture-framework)
  add_test(NAME framework_manifest_api COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/framework_manifest_api_test.py" "${VENTURE_JAVA_HOME}"
    "${manifest_api_classes}" "${VENTURE_FRAMEWORK_JAR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/java/android32-manifest-api.txt")
  set_tests_properties(framework_manifest_api PROPERTIES TIMEOUT 35)
endif()

if(TARGET dynarmic)
  add_executable(venture_jit_pc_observer_test runtime/jit_pc_observer_test.cpp)
  target_link_libraries(venture_jit_pc_observer_test PRIVATE dynarmic merry::mcl)
  add_test(NAME jit_pc_observer COMMAND venture_jit_pc_observer_test)
endif()

# Isolate allocation-failure injection from the broad test suite and runtime.
if(TARGET venture_vulkan)
  add_executable(venture_deferred_queue_error_tests runtime/deferred_queue_error_test.cpp)
  target_include_directories(venture_deferred_queue_error_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/runtime)
  target_link_libraries(venture_deferred_queue_error_tests PRIVATE venture_vulkan doctest::doctest)
  add_test(NAME vulkan_deferred_error_contract COMMAND venture_deferred_queue_error_tests)
endif()
if(TARGET venture_quest_layer AND TARGET venture_mock_openxr_runtime)
  # The Quest compatibility layer through the Khronos loader against the mock
  # runtime wearing each headset profile (mock_openxr_runtime/headsets.h).
  add_executable(venture_quest_layer_tests test_main.cpp runtime/quest_layer_test.cpp)
  target_include_directories(venture_quest_layer_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/mock_openxr_runtime)
  target_link_libraries(venture_quest_layer_tests PRIVATE venture_quest_layer_core venture_common OpenXR::openxr_loader
    Vulkan::Headers doctest::doctest ${CMAKE_DL_LIBS})
  target_compile_definitions(venture_quest_layer_tests PRIVATE
    VENTURE_QUEST_LAYER_FILE="$<TARGET_FILE_NAME:venture_quest_layer>"
    VENTURE_QUEST_LAYER_MANIFEST="${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/quest-layer-explicit/venture_quest_layer.json"
    VENTURE_QUEST_LAYER_IMPLICIT_MANIFEST="${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/venture_quest_layer.json")
  add_dependencies(venture_quest_layer_tests venture_quest_layer venture_mock_openxr_runtime)
  set(venture_quest_layer_profiles quest pico android-xr frame openxr-1.0)
  foreach(headset IN LISTS venture_quest_layer_profiles)
    add_test(NAME quest_layer_${headset} COMMAND venture_quest_layer_tests)
    set_tests_properties(quest_layer_${headset} PROPERTIES TIMEOUT 120 ENVIRONMENT
      "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;XR_API_LAYER_PATH=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/quest-layer-explicit;VENTURE_MOCK_HEADSET=${headset};VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/quest-layer-${headset}-data;VENTURE_QUEST_LAYER_LOG=${CMAKE_CURRENT_BINARY_DIR}/quest-layer-${headset}-data/questlayer.log")
  endforeach()
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/quest-layer-pico-input.json"
    [=[{"profile":"/interaction_profiles/bytedance/pico4_controller","events":[]}]=])
  set_property(TEST quest_layer_pico APPEND PROPERTY ENVIRONMENT
    "VENTURE_MOCK_INPUT=${CMAKE_CURRENT_BINARY_DIR}/quest-layer-pico-input.json")
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/quest-layer-generic-input.json"
    [=[{"profile":"/interaction_profiles/khr/generic_controller","events":[]}]=])
  set_property(TEST quest_layer_android-xr APPEND PROPERTY ENVIRONMENT
    "VENTURE_MOCK_INPUT=${CMAKE_CURRENT_BINARY_DIR}/quest-layer-generic-input.json")
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/quest-layer-simple-input.json"
    [=[{"profile":"/interaction_profiles/khr/simple_controller","events":[]}]=])
  set_property(TEST quest_layer_openxr-1.0 APPEND PROPERTY ENVIRONMENT
    "VENTURE_MOCK_INPUT=${CMAKE_CURRENT_BINARY_DIR}/quest-layer-simple-input.json")
  # A 1.0 runtime without XR_EXT_local_floor: LOCAL_FLOOR comes from STAGE.
  add_test(NAME quest_layer_openxr-1.0_no_local_floor COMMAND venture_quest_layer_tests)
  set_tests_properties(quest_layer_openxr-1.0_no_local_floor PROPERTIES TIMEOUT 120 ENVIRONMENT
    "VENTURE_MOCK_INPUT=${CMAKE_CURRENT_BINARY_DIR}/quest-layer-simple-input.json;XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;XR_API_LAYER_PATH=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/quest-layer-explicit;VENTURE_MOCK_HEADSET=openxr-1.0;VENTURE_MOCK_NO_EXTENSIONS=XR_EXT_local_floor;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/quest-layer-no-floor-data;VENTURE_QUEST_LAYER_LOG=${CMAKE_CURRENT_BINARY_DIR}/quest-layer-no-floor-data/questlayer.log")
endif()
