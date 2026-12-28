if(TARGET venture-framework)

  find_program(VENTURE_JAVA java HINTS "${VENTURE_JAVA_HOME}/bin" REQUIRED)
  set(framework_test_classes "${CMAKE_CURRENT_BINARY_DIR}/classes")
  # List each primary class once, including its package. The sources are
  # all in this directory. A missing class should trigger javac even when
  # FrameworkTest.class is still up to date.
  set(framework_tests
    FrameworkTest AbiProfileTest VMStackTest ProcessExitTest ProcessCommandsTest
    ColdRestartTest LifecycleTest LocalServicesTest SharedFolderTest PreferencesTest
    android/content/res/PackagedAssetTest
    AssetReadTraceTest RecordingHost TestNatives GraphicsTest BitmapIoTest ArrayCollectionsTest ThermalTest
    MenuQuitTest SQLiteTest WebkitTest android/webkit/WebComponentTest
    android/app/DownloadManagerTest AndroidKeyStoreTest InstrumentationProbe)
  set(framework_sources)
  set(framework_outputs)
  foreach(class IN LISTS framework_tests)
    get_filename_component(source "${class}" NAME)
    list(APPEND framework_sources "${CMAKE_CURRENT_SOURCE_DIR}/${source}.java")
    list(APPEND framework_outputs "${framework_test_classes}/${class}.class")
  endforeach()
  add_custom_command(OUTPUT ${framework_outputs}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${framework_test_classes}"
    COMMAND "${VENTURE_JAVAC}" -encoding UTF-8 --release 21 -cp "${VENTURE_FRAMEWORK_JAR}"
      -d "${framework_test_classes}" ${framework_sources}
    DEPENDS "${VENTURE_FRAMEWORK_JAR}" ${framework_sources} VERBATIM)
  add_custom_target(venture_framework_tests ALL DEPENDS ${framework_outputs})
  if(WIN32)
    set(framework_classpath "${VENTURE_FRAMEWORK_JAR}\;${framework_test_classes}")
  else()
    set(framework_classpath "${VENTURE_FRAMEWORK_JAR}:${framework_test_classes}")
  endif()

  # Compile independent, default-package framework tests together. Each
  # still runs in its own JVM so process-wide Android state stays local.
  file(GLOB standalone_tests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/standalone/*Test.java")
  if(standalone_tests)
    set(standalone_classes)
    foreach(source IN LISTS standalone_tests)
      get_filename_component(class "${source}" NAME_WE)
      list(APPEND standalone_classes "${framework_test_classes}/${class}.class")
      string(REGEX REPLACE "Test$" "" stem "${class}")
      string(REGEX REPLACE "([a-z0-9])([A-Z])" "\\1_\\2" stem "${stem}")
      string(TOLOWER "${stem}" stem)
      add_test(NAME framework_${stem} COMMAND "${VENTURE_JAVA}" -Xverify:all -Djava.awt.headless=true
        -cp "${framework_classpath}" "${class}")
      set_tests_properties(framework_${stem} PROPERTIES TIMEOUT 30)
    endforeach()
    add_custom_command(OUTPUT ${standalone_classes}
      COMMAND ${CMAKE_COMMAND} -E make_directory "${framework_test_classes}"
      COMMAND "${VENTURE_JAVAC}" -encoding UTF-8 --release 21 -cp "${VENTURE_FRAMEWORK_JAR}"
        -d "${framework_test_classes}" ${standalone_tests}
      DEPENDS "${VENTURE_FRAMEWORK_JAR}" ${standalone_tests} VERBATIM)
    add_custom_target(venture_standalone_tests DEPENDS ${standalone_classes})
    add_dependencies(venture_framework_tests venture_standalone_tests)
  endif()

  add_test(NAME framework_java COMMAND "${VENTURE_JAVA}" -Xverify:all -cp "${framework_classpath}" FrameworkTest)
  add_test(NAME framework_packaged_asset COMMAND "${VENTURE_JAVA}" -Xverify:all
    -Djava.awt.headless=true -cp "${framework_classpath}" android.content.res.PackagedAssetTest)
  set_tests_properties(framework_packaged_asset PROPERTIES TIMEOUT 30)
  add_test(NAME framework_bitmap_io COMMAND "${VENTURE_JAVA}" -Xverify:all -Djava.awt.headless=true -cp "${framework_classpath}" BitmapIoTest)
  set_tests_properties(framework_bitmap_io PROPERTIES TIMEOUT 30)
  add_test(NAME framework_array_collections COMMAND "${VENTURE_JAVA}" -Xverify:all -cp "${framework_classpath}" ArrayCollectionsTest)
  set_tests_properties(framework_array_collections PROPERTIES TIMEOUT 30)

  set(shared_movies "${CMAKE_CURRENT_BINARY_DIR}/Shared Movies")
  file(MAKE_DIRECTORY "${shared_movies}")
  file(WRITE "${shared_movies}/movie.mp4" "sample")
  add_test(NAME framework_shared_folder COMMAND "${VENTURE_JAVA}" -Xverify:all -cp "${framework_classpath}" SharedFolderTest)
  set_tests_properties(framework_shared_folder PROPERTIES ENVIRONMENT "VENTURE_SHARED_FOLDER=${shared_movies}" TIMEOUT 30)

  add_custom_command(OUTPUT "${framework_test_classes}/BundleValuesTest.class"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${framework_test_classes}"
    COMMAND "${VENTURE_JAVAC}" -encoding UTF-8 --release 21 -cp "${VENTURE_FRAMEWORK_JAR}"
      -d "${framework_test_classes}" "${CMAKE_CURRENT_SOURCE_DIR}/BundleValuesTest.java"
    DEPENDS "${VENTURE_FRAMEWORK_JAR}" BundleValuesTest.java VERBATIM)
  add_custom_target(venture_bundle_values_test DEPENDS "${framework_test_classes}/BundleValuesTest.class")
  add_dependencies(venture_framework_tests venture_bundle_values_test)
  add_test(NAME framework_bundle_values COMMAND "${VENTURE_JAVA}" -Xverify:all -Djava.awt.headless=true -cp "${framework_classpath}" BundleValuesTest)
  set_tests_properties(framework_bundle_values PROPERTIES TIMEOUT 30)

  add_test(NAME framework_preferences COMMAND "${VENTURE_JAVA}" -Xverify:all -cp "${framework_classpath}" PreferencesTest)
  set_tests_properties(framework_preferences PROPERTIES TIMEOUT 30)

  add_custom_command(OUTPUT "${framework_test_classes}/ContentObserverTest.class"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${framework_test_classes}"
    COMMAND "${VENTURE_JAVAC}" -encoding UTF-8 --release 21 -cp "${VENTURE_FRAMEWORK_JAR}"
      -d "${framework_test_classes}" "${CMAKE_CURRENT_SOURCE_DIR}/ContentObserverTest.java"
    DEPENDS "${VENTURE_FRAMEWORK_JAR}" ContentObserverTest.java VERBATIM)
  add_custom_target(venture_content_observers_test DEPENDS "${framework_test_classes}/ContentObserverTest.class")
  add_dependencies(venture_framework_tests venture_content_observers_test)
  add_test(NAME framework_content_observers COMMAND "${VENTURE_JAVA}" -Xverify:all -Djava.awt.headless=true -cp "${framework_classpath}" ContentObserverTest)
  set_tests_properties(framework_content_observers PROPERTIES TIMEOUT 30)

  add_test(NAME framework_webkit COMMAND "${VENTURE_JAVA}" -Xverify:all -cp "${framework_classpath}" WebkitTest)
  set_tests_properties(framework_webkit PROPERTIES TIMEOUT 30)

  add_custom_command(OUTPUT "${framework_test_classes}/EditKeysTest.class"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${framework_test_classes}"
    COMMAND "${VENTURE_JAVAC}" -encoding UTF-8 --release 21 -cp "${VENTURE_FRAMEWORK_JAR}"
      -d "${framework_test_classes}" "${CMAKE_CURRENT_SOURCE_DIR}/EditKeysTest.java"
    DEPENDS "${VENTURE_FRAMEWORK_JAR}" EditKeysTest.java VERBATIM)
  add_custom_target(venture_edit_keys_test DEPENDS "${framework_test_classes}/EditKeysTest.class")
  add_dependencies(venture_framework_tests venture_edit_keys_test)
  add_test(NAME framework_edit_keys COMMAND "${VENTURE_JAVA}" -Xverify:all -Djava.awt.headless=true -cp "${framework_classpath}" EditKeysTest)
  set_tests_properties(framework_edit_keys PROPERTIES TIMEOUT 30)
  add_test(NAME framework_download_manager COMMAND "${VENTURE_JAVA}" -Xverify:all -cp "${framework_classpath}" android.app.DownloadManagerTest)
  set_tests_properties(framework_download_manager PROPERTIES TIMEOUT 60)

  add_custom_command(OUTPUT "${framework_test_classes}/MotionHistoryTest.class"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${framework_test_classes}"
    COMMAND "${VENTURE_JAVAC}" -encoding UTF-8 --release 21 -cp "${VENTURE_FRAMEWORK_JAR}"
      -d "${framework_test_classes}" "${CMAKE_CURRENT_SOURCE_DIR}/MotionHistoryTest.java"
    DEPENDS "${VENTURE_FRAMEWORK_JAR}" MotionHistoryTest.java VERBATIM)
  add_custom_target(venture_motion_history_test DEPENDS "${framework_test_classes}/MotionHistoryTest.class")
  add_dependencies(venture_framework_tests venture_motion_history_test)
  add_test(NAME framework_motion_history COMMAND "${VENTURE_JAVA}" -Xverify:all -Djava.awt.headless=true -cp "${framework_classpath}" MotionHistoryTest)
  set_tests_properties(framework_motion_history PROPERTIES TIMEOUT 30)
  add_test(NAME framework_android_keystore COMMAND "${VENTURE_JAVA}" -Xverify:all -cp "${framework_classpath}" AndroidKeyStoreTest)
  set_tests_properties(framework_android_keystore PROPERTIES TIMEOUT 60)

  add_custom_command(OUTPUT "${framework_test_classes}/NumericValuesTest.class"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${framework_test_classes}"
    COMMAND "${VENTURE_JAVAC}" -encoding UTF-8 --release 21 -cp "${VENTURE_FRAMEWORK_JAR}"
      -d "${framework_test_classes}" "${CMAKE_CURRENT_SOURCE_DIR}/NumericValuesTest.java"
    DEPENDS "${VENTURE_FRAMEWORK_JAR}" NumericValuesTest.java VERBATIM)
  add_custom_target(venture_numeric_values_test DEPENDS "${framework_test_classes}/NumericValuesTest.class")
  add_dependencies(venture_framework_tests venture_numeric_values_test)
  add_test(NAME framework_numeric_values COMMAND "${VENTURE_JAVA}" -Xverify:all -Djava.awt.headless=true -cp "${framework_classpath}" NumericValuesTest)
  set_tests_properties(framework_numeric_values PROPERTIES TIMEOUT 30)

  if(NOT TARGET Python3::Interpreter)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
  endif()

  add_test(NAME framework_jar_storage COMMAND Python3::Interpreter -B
    "${CMAKE_CURRENT_SOURCE_DIR}/framework_jar_storage_test.py" "${VENTURE_FRAMEWORK_JAR}")
  add_test(NAME framework_view_animation_api COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/view_animation_api_test.py" "${VENTURE_FRAMEWORK_JAR}")
  add_test(NAME framework_virtual_files COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/virtual_files_rewrite_test.py" "${VENTURE_FRAMEWORK_JAR}" "${VENTURE_JAVA_BRIDGE_JAR}")
  add_test(NAME framework_android_http COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/android_http_rewrite_test.py" "${VENTURE_FRAMEWORK_JAR}")
  set_tests_properties(framework_android_http PROPERTIES TIMEOUT 120)

  set(locale_test_classes "${framework_test_classes}/LocaleSupportTest.class"
    "${framework_test_classes}/com/venture/runtime/ResourceLocalesTest.class")
  add_custom_command(OUTPUT ${locale_test_classes}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${framework_test_classes}"
    COMMAND "${VENTURE_JAVAC}" -encoding UTF-8 --release 21 -cp "${VENTURE_FRAMEWORK_JAR}"
      -d "${framework_test_classes}" "${CMAKE_CURRENT_SOURCE_DIR}/LocaleSupportTest.java"
      "${CMAKE_CURRENT_SOURCE_DIR}/ResourceLocalesTest.java"
    DEPENDS "${VENTURE_FRAMEWORK_JAR}" LocaleSupportTest.java ResourceLocalesTest.java VERBATIM)
  add_custom_target(venture_locale_support_test DEPENDS ${locale_test_classes})
  add_dependencies(venture_framework_tests venture_locale_support_test)
  add_test(NAME framework_locale_support COMMAND "${VENTURE_JAVA}" -Xverify:all -Djava.awt.headless=true -cp "${framework_classpath}" LocaleSupportTest)
  add_test(NAME framework_resource_locales COMMAND "${VENTURE_JAVA}" -Xverify:all
    -Djava.awt.headless=true -cp "${framework_classpath}" com.venture.runtime.ResourceLocalesTest)
  set_tests_properties(framework_locale_support framework_resource_locales PROPERTIES TIMEOUT 30)

  # R8's superclass-constructor calls on a new-instance (Open Brush, Unity's UnityPlayer).
  add_test(NAME dex_super_init COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/super_init_test.py")
  set_tests_properties(dex_super_init PROPERTIES TIMEOUT 120)

  # Several JVM fixtures take ~16 s even on an idle host. Assertions in the
  # fixtures test behavior; this bound only catches a stalled suite.
  set_tests_properties(framework_java PROPERTIES TIMEOUT 120)

  add_custom_command(OUTPUT "${framework_test_classes}/SystemColorsTest.class"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${framework_test_classes}"
    COMMAND "${VENTURE_JAVAC}" -encoding UTF-8 --release 21 -cp "${VENTURE_FRAMEWORK_JAR}"
      -d "${framework_test_classes}" "${CMAKE_CURRENT_SOURCE_DIR}/SystemColorsTest.java"
    DEPENDS "${VENTURE_FRAMEWORK_JAR}" SystemColorsTest.java VERBATIM)
  add_custom_target(venture_system_colors_test DEPENDS "${framework_test_classes}/SystemColorsTest.class")
  add_dependencies(venture_framework_tests venture_system_colors_test)
  add_test(NAME framework_system_colors COMMAND "${VENTURE_JAVA}" -Xverify:all -Djava.awt.headless=true -cp "${framework_classpath}" SystemColorsTest)
  set_tests_properties(framework_system_colors PROPERTIES TIMEOUT 30)
  foreach(abi IN ITEMS arm64-v8a armeabi-v7a)
    add_test(NAME framework_abi_${abi} COMMAND "${VENTURE_JAVA}" -Xverify:all
      -Dventure.guest.abi=${abi} -cp "${framework_classpath}" AbiProfileTest ${abi})
  endforeach()

  # The file dependencies above track JAR changes. The producer lives
  # in another directory, so each javac target also needs an explicit
  # build order on a clean tree. Standalone tests may be absent.
  foreach(target IN ITEMS venture_framework_tests venture_standalone_tests
                          venture_locale_support_test venture_system_colors_test)
    if(TARGET ${target})
      add_dependencies(${target} venture-framework)
    endif()
  endforeach()
endif()
