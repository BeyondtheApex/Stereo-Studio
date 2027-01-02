target_sources(studio_renderer PRIVATE src/gpu/interop/ExternalMemory.cpp src/renderer/modules/SubmitSet.cpp)
add_subdirectory("${PROJECT_SOURCE_DIR}/tests/gpu/renderer/pass/d3d12" "${CMAKE_CURRENT_BINARY_DIR}/d3d12")
# Test packages use only the public C header, Vulkan and their own shaders.
# None of these DLLs are linked into or discovered by the engine.
set(passCases "${PROJECT_SOURCE_DIR}/tests/gpu/renderer/pass")
add_library(studio_pass_object OBJECT "${passCases}/Filter.cpp")
target_compile_features(studio_pass_object PRIVATE cxx_std_20)
target_compile_definitions(studio_pass_object PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_include_directories(studio_pass_object PRIVATE "${PROJECT_SOURCE_DIR}/src/renderer" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(studio_pass_object PRIVATE Vulkan::Vulkan)
studio_compute_module(studio_pass_object "${passCases}/Filter.slang" filterImage filterImage)
function(studio_test_pass id mode count history revision)
  add_library(studio_pass_${id} SHARED "${passCases}/Export.cpp" $<TARGET_OBJECTS:studio_pass_object>)
  target_include_directories(studio_pass_${id} PRIVATE "${PROJECT_SOURCE_DIR}/src/renderer")
  target_compile_definitions(studio_pass_${id} PRIVATE PASS_MODE=${mode} PASS_BATCH=${count}
    PASS_HISTORY=${history} PASS_NAME="${revision}")
  target_link_libraries(studio_pass_${id} PRIVATE Vulkan::Vulkan)
  set_target_properties(studio_pass_${id} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/pass-dll")
endfunction()
studio_test_pass(single STUDIO_PASS_SINGLE 1 1 pigment)
studio_test_pass(pair STUDIO_PASS_BATCH 2 1 duet)
studio_test_pass(common STUDIO_PASS_INDEPENDENT 1 0 common)
studio_test_pass(replacement STUDIO_PASS_SINGLE 1 1 pigment)
target_compile_definitions(studio_pass_replacement PRIVATE REPLACEMENT=1)
add_library(studio_submit_opaque SHARED "${passCases}/Opaque.cpp" "${passCases}/Suite.cpp" $<TARGET_OBJECTS:studio_pass_object>)
target_include_directories(studio_submit_opaque PRIVATE "${PROJECT_SOURCE_DIR}/src/renderer")
target_compile_features(studio_submit_opaque PRIVATE cxx_std_20)
target_compile_definitions(studio_submit_opaque PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(studio_submit_opaque PRIVATE Vulkan::Vulkan)
set_target_properties(studio_submit_opaque PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/pass-dll")
add_executable(studio_submit_roundtrip "${passCases}/Interop.cpp")
target_link_libraries(studio_submit_roundtrip PRIVATE studio_renderer d3d12)
set_target_properties(studio_submit_roundtrip PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_executable(studio_render_pass "${passCases}/Run.cpp" "${passCases}/Lifecycle.cpp")
target_link_libraries(studio_render_pass PRIVATE studio_renderer)
set_target_properties(studio_render_pass PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")

if(STUDIO_CONTRACT_NODE)
  add_test(NAME studio.renderer.external COMMAND Python3::Interpreter -B "${passCases}/external.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_pass>" "${CMAKE_CURRENT_BINARY_DIR}/external-plans"
    "$<TARGET_FILE:studio_pass_single>" "$<TARGET_FILE:studio_pass_pair>"
    "$<TARGET_FILE:studio_pass_common>" "$<TARGET_FILE:studio_pass_replacement>")
  set_tests_properties(studio.renderer.external PROPERTIES TIMEOUT 360 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
  add_test(NAME studio.renderer.named_passes COMMAND Python3::Interpreter -B "${passCases}/named.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_pass>" "${CMAKE_CURRENT_BINARY_DIR}/named-plans"
    "$<TARGET_FILE:studio_pass_single>" "$<TARGET_FILE:studio_pass_pair>"
    "$<TARGET_FILE:studio_pass_common>" "$<TARGET_FILE:studio_pass_replacement>" "$<TARGET_FILE:studio_submit_opaque>")
  set_tests_properties(studio.renderer.named_passes PROPERTIES TIMEOUT 240 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
if(STUDIO_CONTRACT_NODE)
  add_test(NAME studio.renderer.interop COMMAND Python3::Interpreter -B "${passCases}/interop.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_pass>" "${CMAKE_CURRENT_BINARY_DIR}/interop-plans"
    "$<TARGET_FILE:studio_pass_single>" "$<TARGET_FILE:studio_pass_pair>"
    "$<TARGET_FILE:studio_pass_common>" "$<TARGET_FILE:studio_pass_replacement>"
    "$<TARGET_FILE:studio_submit_d3d12>" "$<TARGET_FILE:studio_submit_opaque>" "$<TARGET_FILE:studio_submit_roundtrip>")
  set_tests_properties(studio.renderer.interop PROPERTIES TIMEOUT 240 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()

# Direct callers live only in this test host. Its kernels are built from
# exactly the same object files as the separately loaded test packages.
add_executable(studio_pass_plain "${passCases}/Timing.cpp")
target_compile_definitions(studio_pass_plain PRIVATE STUDIO_COST_PLAIN)
target_link_libraries(studio_pass_plain PRIVATE studio_renderer)
set_target_properties(studio_pass_plain PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_executable(studio_pass_cost "${passCases}/Timing.cpp" "${passCases}/Direct.cpp"
    $<TARGET_OBJECTS:studio_pass_object>)
target_link_libraries(studio_pass_cost PRIVATE studio_renderer studio_submit_direct)
set_target_properties(studio_pass_cost PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
if(STUDIO_CONTRACT_NODE)
    add_test(NAME studio.renderer.pass_cost COMMAND Python3::Interpreter -B "${passCases}/cost.py" prepare
        --node "${STUDIO_CONTRACT_NODE}" --host "$<TARGET_FILE:studio_pass_cost>"
        --plain "$<TARGET_FILE:studio_pass_plain>" --out "${CMAKE_CURRENT_BINARY_DIR}/cost-plans" --single "$<TARGET_FILE:studio_pass_single>"
        --prism "$<TARGET_FILE:studio_submit_d3d12>" --checker "$<TARGET_FILE:studio_render_pass>")
    set_tests_properties(studio.renderer.pass_cost PROPERTIES TIMEOUT 360 ENVIRONMENT
        "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
