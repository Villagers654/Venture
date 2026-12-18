add_library(venture_audio STATIC
  miniaudio_impl.c
  audio.cpp
  output_mirror.cpp
  ../media/media.cpp
  ../media/vulkan_video.cpp
  ../hle/aaudio/aaudio.cpp
  ../hle/opensles/opensles.cpp
  ../hle/ovrplatform/microphone.cpp
)
target_include_directories(venture_audio PUBLIC ${PROJECT_SOURCE_DIR}/src/runtime)
target_include_directories(venture_audio SYSTEM PUBLIC ${miniaudio_SOURCE_DIR})
target_compile_definitions(venture_audio PUBLIC MA_NO_DECODING MA_NO_ENCODING
  MA_NO_RESOURCE_MANAGER MA_NO_NODE_GRAPH MA_NO_ENGINE MA_NO_GENERATION)
target_link_libraries(venture_audio PUBLIC venture_common venture_runtime venture_hle)
# VENTURE_FFMPEG_ROOT: cmake/FFmpegDependency.cmake (the target's verified build).
if(NOT EXISTS "${VENTURE_FFMPEG_ROOT}/include/libavformat/avformat.h")
  message(FATAL_ERROR "Missing FFmpeg headers: run python tools/bootstrap.py --ffmpeg")
endif()
target_include_directories(venture_audio SYSTEM PRIVATE "${VENTURE_FFMPEG_ROOT}/include")
# Use the same header-only CUDA driver ABI as our pinned FFmpeg. Older
# media bundles without an NVDEC entry point can still use Vulkan/D3D11VA.
if(EXISTS "${VENTURE_FFMPEG_ROOT}/include/ffnvcodec/dynlink_loader.h")
  target_compile_definitions(venture_audio PRIVATE VENTURE_NVDEC=1)
endif()
if(VENTURE_FFMPEG_VERSION VERSION_LESS 8.1.4)
  target_compile_definitions(venture_audio PRIVATE VENTURE_LEGACY_FFMPEG_AVC=1)
endif()
if(NOT EXISTS "${VENTURE_FFMPEG_ROOT}/share/licenses/video-decode.patch")
  # Older local media bundles can submit a larger AV1 frame to an undersized
  # GPU session. Use dav1d with GPU presentation until they are updated.
  target_compile_definitions(venture_audio PRIVATE VENTURE_LEGACY_FFMPEG_AV1=1)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND EXISTS "${VENTURE_FFMPEG_ROOT}/include/va/va.h")
  target_compile_definitions(venture_audio PRIVATE VENTURE_VAAPI=1)
endif()
# Vulkan Video pictures are converted by a compute shader (media/vulkan_video.cpp).
# Vulkan::Headers and glslang-standalone are defined by later subdirectories;
# both resolve at generation time.
target_link_libraries(venture_audio PRIVATE Vulkan::Headers)
if(NOT TARGET Python3::Interpreter)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
endif()
set(media_generated ${CMAKE_CURRENT_BINARY_DIR}/generated)
foreach(media_shader IN ITEMS yuv_rgba yuv_nv12 yuv_mapped)
  set(module ${media_generated}/${media_shader}_comp)
  set(source ${PROJECT_SOURCE_DIR}/src/runtime/media/shaders/${media_shader}.comp)
  add_custom_command(OUTPUT ${module}.inc
    COMMAND ${CMAKE_COMMAND} -E make_directory ${media_generated}
    COMMAND $<TARGET_FILE:glslang-standalone> -V --target-env vulkan1.3 ${source} -o ${module}.spv
    COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/codegen/vk_spirv.py ${module}.spv ${module}.inc
    DEPENDS glslang-standalone ${source} ${PROJECT_SOURCE_DIR}/tools/codegen/vk_spirv.py
    VERBATIM)
  target_sources(venture_audio PRIVATE ${module}.inc)
endforeach()
target_include_directories(venture_audio PRIVATE ${media_generated})
if(WIN32)
  target_compile_definitions(venture_audio PUBLIC MA_ENABLE_WASAPI MA_ENABLE_NULL)
  target_sources(venture_audio PRIVATE ../platform/win32/audio_endpoints.cpp)
  target_link_libraries(venture_audio PRIVATE ole32)
else()
  # SDL3 audio is the only device backend (platform/posix/audio_sdl.cpp); null
  # serves the test executables.
  target_compile_definitions(venture_audio PUBLIC MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_CUSTOM MA_ENABLE_NULL)
  target_sources(venture_audio PRIVATE ../platform/posix/audio_endpoints.cpp ../platform/posix/audio_sdl.cpp)
  find_package(Threads REQUIRED)
  target_link_libraries(venture_audio PRIVATE SDL3::SDL3-static Threads::Threads ${CMAKE_DL_LIBS} m)
endif()
