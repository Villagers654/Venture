# Explicitly opted into via VENTURE_ANDROID_HOST_CHECK. Keep this launcher
# offline, separately installable, and independent of a local game's files.
if(VENTURE_TEST_XR_FALLBACKS OR VENTURE_TEST_FIXED_POSE)
  message(FATAL_ERROR "Build the host check with the real Khronos loader.")
endif()
target_compile_definitions(venture PRIVATE VENTURE_ANDROID_HOST_CHECK)
add_library(venture_orbit SHARED orbit.cpp)
target_link_libraries(venture_orbit PRIVATE openxr_loader OpenXR::headers GLESv3 EGL android log ${CMAKE_DL_LIBS})
target_link_options(venture_orbit PRIVATE -Wl,--no-undefined -Wl,--exclude-libs,ALL)
set_target_properties(venture_orbit PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

set(builder ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py)
# A diagnostic must always use the development key, even in a release shell.
set(sign ${CMAKE_COMMAND} -E env --unset=VENTURE_APK_KEYSTORE --unset=VENTURE_APK_KEYSTORE_PASS
  --unset=VENTURE_APK_KEY_ALIAS $<TARGET_FILE:Python3::Interpreter> ${builder})
set(apk_args --build-tools ${VENTURE_ANDROID_BUILD_TOOLS}
  --android-jar ${VENTURE_ANDROID_JAR} --java-home ${VENTURE_ANDROID_JAVA_HOME}
  --min-sdk ${VENTURE_ANDROID_API} --target-sdk ${VENTURE_ANDROID_TARGET_SDK}
  --lib $<TARGET_FILE:venture_orbit> --strip ${CMAKE_STRIP}
  --java ${CMAKE_CURRENT_SOURCE_DIR}/RunReport.java)
set(orbit ${CMAKE_BINARY_DIR}/apk/venture-orbit-control-arm64.apk)
set(check ${CMAKE_BINARY_DIR}/apk/venture-${PROJECT_VERSION}-host-check-arm64.apk)
set(app ${PROJECT_SOURCE_DIR}/src/android_app)
set(here ${CMAKE_CURRENT_SOURCE_DIR})
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/orbit-res)
file(GLOB_RECURSE resources CONFIGURE_DEPENDS ${app}/res/*)
add_custom_command(OUTPUT ${orbit}
  COMMAND ${sign} ${apk_args}
    --manifest ${here}/orbit/AndroidManifest.xml --res ${CMAKE_CURRENT_BINARY_DIR}/orbit-res
    --icon-svg ${here}/orbit.svg --java ${here}/orbit/OrbitActivity.java
    --version 1.0 --work ${CMAKE_CURRENT_BINARY_DIR}/orbit-work --out ${orbit}
  DEPENDS venture_orbit ${builder} orbit/AndroidManifest.xml orbit/OrbitActivity.java RunReport.java orbit.svg
  COMMENT "Signing the standalone Orbit Check control" VERBATIM)
add_custom_command(OUTPUT ${check}
  COMMAND ${sign} ${apk_args}
    --manifest ${here}/AndroidManifest.xml --resource-package org.venture_emu.venture
    --res ${app}/res --icon-svg ${here}/host.svg
    --java ${app}/java --java ${app}/shared --java ${venture_sdl_java} --java ${here}/launcher
    --jar-classes ${VENTURE_ANDROID_BUILD_TOOLS}/lib/apksigner.jar=com/android/apksig/
    --lib $<TARGET_FILE:venture> --stored-asset orbit.apk=${orbit}
    --version ${PROJECT_VERSION} --work ${CMAKE_CURRENT_BINARY_DIR}/host-work --out ${check}
  DEPENDS venture ${orbit} ${builder} ${venture_app_java} ${venture_sdl_java_files} ${resources}
    AndroidManifest.xml launcher/HostCheckActivity.java launcher/OrbitFactory.java RunReport.java host.svg
  COMMENT "Packaging Venture Host Check and the unchanged signed control" VERBATIM)
add_custom_target(venture_host_check_apk ALL
  COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/android/check_host_check.py
    ${check} ${orbit} --build-tools ${VENTURE_ANDROID_BUILD_TOOLS} --java-home ${VENTURE_ANDROID_JAVA_HOME}
  DEPENDS ${check}
  COMMENT "Verifying the hosted and standalone Orbit Check pair" VERBATIM)
