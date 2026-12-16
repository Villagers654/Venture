# Some generations of libOVRPlugin import their C++ exception ABI from
# libvrapi's dependencies. Android won't search an unrelated app library.
set(venture_vrapi_map ${CMAKE_CURRENT_LIST_DIR}/exports.map)
if(ANDROID_ABI STREQUAL "armeabi-v7a")
  set(gnu_dir ${CMAKE_CURRENT_BINARY_DIR}/legacy-gnu)
  set(gnu_files ${gnu_dir}/libsupc++.a ${gnu_dir}/libgcc.a ${gnu_dir}/NOTICE
                ${gnu_dir}/COPYING.RUNTIME ${gnu_dir}/COPYING3)
  add_custom_command(OUTPUT ${gnu_files}
    COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/android/fetch_legacy_abi.py ${gnu_dir}
    DEPENDS ${PROJECT_SOURCE_DIR}/tools/android/fetch_legacy_abi.py VERBATIM)
  add_custom_target(venture_legacy_objects DEPENDS ${gnu_files})
  add_library(venture_legacy_abi SHARED ${CMAKE_CURRENT_LIST_DIR}/legacy_abi.c)
  add_dependencies(venture_legacy_abi venture_legacy_objects)
  target_link_options(venture_legacy_abi PRIVATE
    -Wl,--version-script=${CMAKE_CURRENT_LIST_DIR}/legacy_abi.map
    -Wl,--undefined=__aeabi_dsub,--undefined=__aeabi_ui2d,--undefined=__aeabi_ul2d)
  set_property(TARGET venture_legacy_abi APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/legacy_abi.map)
  target_link_libraries(venture_legacy_abi PRIVATE
    -Wl,--whole-archive ${gnu_dir}/libsupc++.a -Wl,--no-whole-archive ${gnu_dir}/libgcc.a)
  # Resolve the bridge's own C++ references before including the legacy DSO.
  target_link_options(venture_vrapi PRIVATE -Wl,--exclude-libs,ALL)
  target_link_libraries(venture_vrapi PRIVATE
    -Wl,--start-group c++_static c++abi unwind -Wl,--end-group
    -Wl,--push-state,--no-as-needed venture_legacy_abi -Wl,--pop-state)
else()
  # AArch64 uses the same LLVM exception ABI as our NDK.
  # The NDK's unwinder marks its entry points hidden even for shared
  # libraries. Use a private archive copy so the legacy plugin can reach
  # the exact same unwinder as the bridge without exposing other symbols.
  file(GLOB ndk_unwind "${VENTURE_ANDROID_NDK}/toolchains/llvm/prebuilt/*/lib/clang/*/lib/linux/aarch64/libunwind.a")
  list(LENGTH ndk_unwind count)
  if(NOT count EQUAL 1)
    message(FATAL_ERROR "Expected one AArch64 unwinder in the pinned NDK")
  endif()
  set(unwind_copy ${CMAKE_CURRENT_BINARY_DIR}/libventure_unwind.a)
  add_custom_command(OUTPUT ${unwind_copy}
    COMMAND ${CMAKE_OBJCOPY} --set-symbol-visibility=_Unwind_Resume=default
      --set-symbol-visibility=_Unwind_RaiseException=default
      --set-symbol-visibility=_Unwind_DeleteException=default ${ndk_unwind} ${unwind_copy}
    DEPENDS ${ndk_unwind} VERBATIM)
  add_custom_target(venture_unwind_archive DEPENDS ${unwind_copy})
  add_dependencies(venture_vrapi venture_unwind_archive)
  target_link_libraries(venture_vrapi PRIVATE ${unwind_copy})
  set(legacy_symbols
    __dynamic_cast _Unwind_Resume _ZNSt9exceptionD2Ev _ZSt9terminatev _ZTISt9exception
    _ZTVN10__cxxabiv117__class_type_infoE _ZTVN10__cxxabiv120__si_class_type_infoE
    _ZTVN10__cxxabiv121__vmi_class_type_infoE
    __cxa_allocate_exception __cxa_begin_catch __cxa_current_primary_exception
    __cxa_decrement_exception_refcount __cxa_end_catch __cxa_free_exception
    __cxa_increment_exception_refcount __cxa_rethrow __cxa_rethrow_primary_exception
    __cxa_throw __cxa_uncaught_exceptions __cxa_pure_virtual __gxx_personality_v0
    # And the rest of what Meta's libvrapi.so exported for Resident Evil 4's
    # plugin: the dependent-exception and globals ABI, the demangler, the
    # unwinder's raise and delete, and the standard exception types' type
    # info, vtables and destructors (bad_array_length from bad_array_length.cpp).
    __cxa_allocate_dependent_exception __cxa_free_dependent_exception __cxa_call_unexpected
    __cxa_current_exception_type __cxa_demangle __cxa_get_globals __cxa_get_globals_fast
    _Unwind_RaiseException _Unwind_DeleteException _ZTIv
    _ZTISt8bad_cast _ZTVSt8bad_cast _ZNSt8bad_castD1Ev
    _ZTISt9bad_alloc _ZTVSt9bad_alloc _ZNSt9bad_allocD1Ev
    _ZTISt10bad_typeid _ZTVSt10bad_typeid _ZNSt10bad_typeidD1Ev
    _ZTISt20bad_array_new_length _ZTVSt20bad_array_new_length _ZNSt20bad_array_new_lengthD1Ev
    _ZTISt16bad_array_length _ZTVSt16bad_array_length _ZNSt16bad_array_lengthD1Ev)
  target_sources(venture_vrapi PRIVATE ${CMAKE_CURRENT_LIST_DIR}/bad_array_length.cpp)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${venture_vrapi_map})
  file(READ ${venture_vrapi_map} symbols)
  foreach(name IN LISTS legacy_symbols)
    string(REPLACE "  local:" "    ${name};\n  local:" symbols "${symbols}")
    target_link_options(venture_vrapi PRIVATE -Wl,--undefined=${name})
  endforeach()
  set(venture_vrapi_map ${CMAKE_CURRENT_BINARY_DIR}/vrapi.map)
  file(CONFIGURE OUTPUT ${venture_vrapi_map} CONTENT "${symbols}")
endif()
