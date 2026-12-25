include(${PROJECT_SOURCE_DIR}/cmake/JavaHome.cmake)
find_program(VENTURE_JAVAC javac HINTS "${VENTURE_HOST_JAVA_HOME}/bin" NO_DEFAULT_PATH REQUIRED)
find_program(VENTURE_JAR jar HINTS "${VENTURE_HOST_JAVA_HOME}/bin" NO_DEFAULT_PATH REQUIRED)
set(VENTURE_ANDROID_RESOURCES "${PROJECT_SOURCE_DIR}/.deps/framework-res/root")
# aapt2 reduces the framework resources to the display's density
# (finish_framework_jar.py). Google builds aapt2 for x86-64 hosts only; an arm64
# host keeps every density.
set(VENTURE_FRAMEWORK_DENSITY_ARGS "")
if(CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
  include(${PROJECT_SOURCE_DIR}/cmake/AndroidSdk.cmake)
  if(CMAKE_HOST_WIN32)
    set(VENTURE_FRAMEWORK_DENSITY_ARGS --aapt2 "${VENTURE_ANDROID_BUILD_TOOLS}/aapt2.exe")
  else()
    set(VENTURE_FRAMEWORK_DENSITY_ARGS --aapt2 "${VENTURE_ANDROID_BUILD_TOOLS}/aapt2")
  endif()
endif()
if(NOT EXISTS "${VENTURE_ANDROID_RESOURCES}/venture/android-32/resources.arsc")
  message(FATAL_ERROR "Missing Android resources: python tools/bootstrap.py --jdk")
endif()
if(NOT EXISTS "${PROJECT_SOURCE_DIR}/.deps/framework-res/android-32.hierarchy.tsv")
  message(FATAL_ERROR "Missing compiler-only Android ancestry: python tools/bootstrap.py --jdk")
endif()
file(GLOB_RECURSE VENTURE_FRAMEWORK_JAVA CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.java")
list(APPEND VENTURE_FRAMEWORK_JAVA "${CMAKE_CURRENT_SOURCE_DIR}/../bridge/com/venture/runtime/NativeMethods.java")
list(APPEND VENTURE_FRAMEWORK_JAVA "${CMAKE_CURRENT_SOURCE_DIR}/../bridge/com/venture/runtime/MethodHooks.java")
list(APPEND VENTURE_FRAMEWORK_JAVA "${CMAKE_CURRENT_SOURCE_DIR}/../bridge/com/venture/runtime/GuestReflection.java")
# A pre-rebrand build tree may still contain classes from the released package.
# Use a fresh generation and package only the current resource subtree.
set(VENTURE_FRAMEWORK_CLASSES "${CMAKE_CURRENT_BINARY_DIR}/classes-venture")
set(VENTURE_FRAMEWORK_JAR "${CMAKE_BINARY_DIR}/bin/venture-framework.jar" CACHE INTERNAL "Android framework jar")
set(VENTURE_FRAMEWORK_ARGS "")
foreach(source IN LISTS VENTURE_FRAMEWORK_JAVA)
  string(APPEND VENTURE_FRAMEWORK_ARGS "\"${source}\"\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/sources.txt" CONTENT "${VENTURE_FRAMEWORK_ARGS}")
# Compiled into an empty folder, so a removed source leaves no class behind.
add_custom_command(OUTPUT "${VENTURE_FRAMEWORK_JAR}"
  COMMAND ${CMAKE_COMMAND} -E rm -rf "${VENTURE_FRAMEWORK_CLASSES}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${VENTURE_FRAMEWORK_CLASSES}" "${CMAKE_BINARY_DIR}/bin"
  COMMAND "${VENTURE_JAVAC}" -encoding UTF-8 --release 21 -d "${VENTURE_FRAMEWORK_CLASSES}" "@${CMAKE_CURRENT_BINARY_DIR}/sources.txt"
  COMMAND "${VENTURE_JAR}" --create --file "${VENTURE_FRAMEWORK_JAR}" -C "${VENTURE_FRAMEWORK_CLASSES}" . -C "${VENTURE_ANDROID_RESOURCES}" venture
    -C "${CMAKE_CURRENT_SOURCE_DIR}" NOTICE -C "${CMAKE_CURRENT_SOURCE_DIR}" APACHE-2.0.txt
    -C "${CMAKE_CURRENT_SOURCE_DIR}" org/xmlpull/v1/LICENSE.txt
  COMMAND Python3::Interpreter "${PROJECT_SOURCE_DIR}/tools/dex/finish_framework_jar.py" "${VENTURE_FRAMEWORK_JAR}" ${VENTURE_FRAMEWORK_DENSITY_ARGS}
  DEPENDS ${VENTURE_FRAMEWORK_JAVA} "${PROJECT_SOURCE_DIR}/tools/dex/finish_framework_jar.py" "${CMAKE_CURRENT_BINARY_DIR}/sources.txt" NOTICE APACHE-2.0.txt org/xmlpull/v1/LICENSE.txt
    "${VENTURE_ANDROID_RESOURCES}/venture/android-32/resources.arsc" "${VENTURE_ANDROID_RESOURCES}/venture/android-32/NOTICE.txt"
  VERBATIM)
add_custom_target(venture-framework ALL DEPENDS "${VENTURE_FRAMEWORK_JAR}")

# The library compiles against contracts alone. The integrator supplies JVM,
# core and libandroid definitions when the launch entry is called.
add_library(venture_java_framework STATIC ../app_launcher.cpp ../natives/framework_natives.cpp ../natives/display_bridge.cpp ../natives/path_bridge.cpp ../natives/runtime_bridge.cpp ../natives/audio_bridge.cpp)
target_sources(venture_java_framework PRIVATE ../natives/graphics_bridge.cpp ../natives/sqlite_bridge.cpp)
target_sources(venture_java_framework PRIVATE ../natives/media_bridge.cpp ../natives/surface_texture_bridge.cpp ../natives/image_reader_bridge.cpp)
target_include_directories(venture_java_framework PUBLIC "${PROJECT_SOURCE_DIR}/src/runtime"
  PRIVATE "${VENTURE_JAVA_HOME}/include")
if(WIN32)
  target_include_directories(venture_java_framework PRIVATE "${VENTURE_JAVA_HOME}/include/win32" "${sqlite_SOURCE_DIR}")
  target_sources(venture_java_framework PRIVATE ../../platform/win32/network.cpp ../../platform/win32/sqlite_library.cpp
    ../../platform/win32/sqlite_reads.cpp)
  set_source_files_properties(../../platform/win32/sqlite_reads.cpp PROPERTIES COMPILE_OPTIONS "-fms-extensions")
  target_link_libraries(venture_java_framework PRIVATE iphlpapi ole32 uuid)
else()
  target_include_directories(venture_java_framework PRIVATE "${VENTURE_JAVA_HOME}/include/linux")
  target_sources(venture_java_framework PRIVATE ../../platform/posix/network.cpp ../../platform/posix/sqlite_library.cpp)
  target_link_libraries(venture_java_framework PRIVATE ${CMAKE_DL_LIBS})
endif()
target_sources(venture_java_framework PRIVATE ../natives/horizon_bridge.cpp)
target_link_libraries(venture_java_framework PUBLIC venture_common venture_java venture_android venture_audio venture_gfx venture_ovrplatform)
target_link_libraries(venture_java_framework PRIVATE venture_hle)
target_link_libraries(venture_java_framework PRIVATE venture_vulkan)
add_dependencies(venture_java_framework venture-framework)
