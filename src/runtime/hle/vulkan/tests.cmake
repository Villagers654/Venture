# Integrated tests use real core, graphics and native-window implementations.
if(NOT TARGET Python3::Interpreter)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
endif()
target_sources(venture_tests PRIVATE runtime/vulkan_test.cpp runtime/vulkan_shader_test.cpp runtime/vulkan_subpass_sync_test.cpp runtime/vulkan_breadcrumb_test.cpp runtime/vulkan_fault_markers_test.cpp runtime/vulkan_callbacks_test_support.cpp)
target_sources(venture_tests PRIVATE runtime/deferred_queues_test.cpp runtime/vulkan_fastpath_test.cpp)
target_sources(venture_tests PRIVATE runtime/vulkan_tracked_layouts_test.cpp)

target_sources(venture_tests PRIVATE runtime/vulkan_recording_test.cpp)
add_test(NAME vulkan_recording COMMAND venture_tests "--test-case=Vulkan recording replay" --no-skip=true)
set_tests_properties(vulkan_recording PROPERTIES LABELS "gpu;benchmark" TIMEOUT 90
  FAIL_REGULAR_EXPRESSION "test cases:[ ]+0[ ]+[|]"
  ENVIRONMENT "VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/vulkan-recording-data")

target_link_libraries(venture_tests PRIVATE venture_vulkan)

target_sources(venture_tests PRIVATE runtime/vulkan_texture_test.cpp)
target_sources(venture_tests PRIVATE runtime/vulkan_multiview_test.cpp runtime/vulkan_subpass_inputs_test.cpp)
target_include_directories(venture_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
foreach(stage vert frag)
  add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/vulkan_multiview.${stage}.inc
    COMMAND $<TARGET_FILE:glslang-standalone> -V --target-env vulkan1.1
      ${PROJECT_SOURCE_DIR}/tests/runtime/vulkan_multiview.${stage}
      -o ${CMAKE_CURRENT_BINARY_DIR}/vulkan_multiview.${stage}.spv
    COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/codegen/vk_spirv.py
      ${CMAKE_CURRENT_BINARY_DIR}/vulkan_multiview.${stage}.spv
      ${CMAKE_CURRENT_BINARY_DIR}/vulkan_multiview.${stage}.inc
    DEPENDS glslang-standalone runtime/vulkan_multiview.${stage} ${PROJECT_SOURCE_DIR}/tools/codegen/vk_spirv.py
    VERBATIM)
  target_sources(venture_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/vulkan_multiview.${stage}.inc)
endforeach()
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/vulkan_texture_guest_compute.comp.inc
  COMMAND $<TARGET_FILE:glslang-standalone> -V --target-env vulkan1.0
    ${PROJECT_SOURCE_DIR}/tests/runtime/vulkan_texture_guest_compute.comp
    -o ${CMAKE_CURRENT_BINARY_DIR}/vulkan_texture_guest_compute.comp.spv
  COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/codegen/vk_spirv.py
    ${CMAKE_CURRENT_BINARY_DIR}/vulkan_texture_guest_compute.comp.spv
    ${CMAKE_CURRENT_BINARY_DIR}/vulkan_texture_guest_compute.comp.inc
  DEPENDS glslang-standalone runtime/vulkan_texture_guest_compute.comp ${PROJECT_SOURCE_DIR}/tools/codegen/vk_spirv.py
  VERBATIM)
target_sources(venture_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/vulkan_texture_guest_compute.comp.inc)
foreach(env 1.0 1.1)
  add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/vulkan_subpass_inputs.${env}.inc
    COMMAND $<TARGET_FILE:glslang-standalone> -V --target-env vulkan${env}
      ${PROJECT_SOURCE_DIR}/tests/runtime/vulkan_subpass_inputs.frag
      -o ${CMAKE_CURRENT_BINARY_DIR}/vulkan_subpass_inputs.${env}.spv
    COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/codegen/vk_spirv.py
      ${CMAKE_CURRENT_BINARY_DIR}/vulkan_subpass_inputs.${env}.spv
      ${CMAKE_CURRENT_BINARY_DIR}/vulkan_subpass_inputs.${env}.inc
    DEPENDS glslang-standalone runtime/vulkan_subpass_inputs.frag ${PROJECT_SOURCE_DIR}/tools/codegen/vk_spirv.py
    VERBATIM)
  target_sources(venture_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/vulkan_subpass_inputs.${env}.inc)
endforeach()
# Foveation on a real GPU: VENTURE_FOVEATION is read once per process, so the
# case runs in its own process with fixed foveation on.
target_sources(venture_tests PRIVATE runtime/foveation_vulkan_test.cpp)
foreach(stage vert frag)
  add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/foveation_vulkan.${stage}.inc
    COMMAND $<TARGET_FILE:glslang-standalone> -V --target-env vulkan1.0
      ${PROJECT_SOURCE_DIR}/tests/runtime/foveation_vulkan.${stage}
      -o ${CMAKE_CURRENT_BINARY_DIR}/foveation_vulkan.${stage}.spv
    COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/codegen/vk_spirv.py
      ${CMAKE_CURRENT_BINARY_DIR}/foveation_vulkan.${stage}.spv
      ${CMAKE_CURRENT_BINARY_DIR}/foveation_vulkan.${stage}.inc
    DEPENDS glslang-standalone runtime/foveation_vulkan.${stage} ${PROJECT_SOURCE_DIR}/tools/codegen/vk_spirv.py
    VERBATIM)
  target_sources(venture_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/foveation_vulkan.${stage}.inc)
endforeach()
add_test(NAME gfx_foveation COMMAND venture_tests
  "--test-case=Foveation shades an eye pass's edges in coarse fragments on the GPU,Foveation replaces a game's own density map on an eye pass,Foveation fills a swapchain's density map with its pattern on a GPU with density maps,Foveation renders with density maps instead of shading-rate attachments on a tiler")
set_tests_properties(gfx_foveation PROPERTIES ENVIRONMENT VENTURE_FOVEATION=fixed)
target_link_libraries(venture_tests PRIVATE ${VENTURE_ASTCENC})
if(UNIX)
  target_link_libraries(venture_tests PRIVATE ${CMAKE_DL_LIBS})
endif()

# Terminal allocator cases leave irreversible quit state: one process each.
target_sources(venture_tests PRIVATE runtime/terminal_allocator_test.cpp runtime/compatible_allocator_test.cpp)
add_test(NAME vulkan_terminal_allocator COMMAND venture_tests
  "--test-case=Terminal allocator bridge drains a real native device without guest reentry" --no-skip=true)
add_test(NAME vulkan_compatible_allocators COMMAND venture_tests
  "--test-case=Compatible allocator records preserve cross-record ownership" --no-skip=true)
add_test(NAME vulkan_throwing_allocator COMMAND venture_tests
  "--test-case=Throwing allocator callback cannot report clean terminal ownership" --no-skip=true)
add_test(NAME vulkan_stopped_allocator COMMAND venture_tests
  "--test-case=Stopped guest allocator serves native calls before the terminal bridge" --no-skip=true)

target_sources(venture_tests PRIVATE runtime/vulkan_lifecycle_test.cpp)
add_test(NAME vulkan_lifecycle COMMAND venture_tests
  "--test-case=Vulkan command lifetime replay,Vulkan command pool loader and reset failure" --no-skip=true)
set_tests_properties(vulkan_lifecycle PROPERTIES LABELS "gpu;benchmark" TIMEOUT 90
  FAIL_REGULAR_EXPRESSION "test cases:[ ]+[01][ ]+[|]"
  ENVIRONMENT "XR_RUNTIME_JSON=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mock_openxr_runtime.json;VENTURE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/vulkan-lifecycle-data")
