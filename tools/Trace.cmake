# The test driver and the public renderer use the same device and SBT code.
set(traceSource "${src}/../tests/gpu/trace")
set(traceOut "${CMAKE_CURRENT_BINARY_DIR}/ray-programs")
add_executable(studio_ray_trace "${traceSource}/Trace.cpp")
target_link_libraries(studio_ray_trace PRIVATE studio_renderer)
set_target_properties(studio_ray_trace PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
function(studio_trace_fixture file entry)
  set(out "${traceOut}/${entry}.spv")
  add_custom_command(OUTPUT "${out}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${traceOut}"
    COMMAND "${SLANGC}" "${traceSource}/${file}.slang" -entry "${entry}" -profile spirv_1_5
      -target spirv -capability spvRayTracingKHR -fvk-use-entrypoint-name -o "${out}"
    COMMAND "${VAL}" --target-env vulkan1.4 "${out}"
    DEPENDS "${traceSource}/${file}.slang" "${traceSource}/Payload.slangh" VERBATIM)
  target_sources(studio_ray_trace PRIVATE "${out}")
endfunction()
studio_trace_fixture(Launch launch)
studio_trace_fixture(Miss missRay)
studio_trace_fixture(Hit hitRay)
foreach(mode IN ITEMS off tracing combined)
  add_test(NAME studio.gpu.trace.${mode} COMMAND studio_ray_trace "${traceOut}" "${mode}")
  set_tests_properties(studio.gpu.trace.${mode} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90 ENVIRONMENT
    "VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endforeach()

add_executable(studio_ray_renderer "${traceSource}/Renderer.cpp")
target_link_libraries(studio_ray_renderer PRIVATE studio_renderer)
set_target_properties(studio_ray_renderer PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_executable(studio_ray_study "${traceSource}/study/Study.cpp")
target_link_libraries(studio_ray_study PRIVATE studio_renderer)
target_include_directories(studio_ray_study PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set_target_properties(studio_ray_study PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
studio_compute_module(studio_ray_study "${traceSource}/study/Grid.slang" makeGrid studyGrid)
studio_compute_module(studio_ray_study "${traceSource}/study/Light.slang" lightField studyLight)
add_executable(studio_ray_hybrid "${traceSource}/hybrid/Hybrid.cpp")
add_executable(studio_ray_shapes "${traceSource}/shapes/Shapes.cpp")
add_executable(studio_ray_groups "${traceSource}/groups/Groups.cpp")
target_link_libraries(studio_ray_groups PRIVATE studio_renderer)
set_target_properties(studio_ray_groups PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
target_link_libraries(studio_ray_shapes PRIVATE studio_renderer)
set_target_properties(studio_ray_shapes PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
target_link_libraries(studio_ray_hybrid PRIVATE studio_renderer)
set_target_properties(studio_ray_hybrid PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_executable(studio_surface_stream "${traceSource}/stream/Stage.cpp")
target_link_libraries(studio_surface_stream PRIVATE studio_renderer studio_digest)
set_target_properties(studio_surface_stream PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
if(WIN32)
  # WDDM accounting stays outside the renderer, player and timing build.
  add_executable(studio_surface_residency EXCLUDE_FROM_ALL "${traceSource}/stream/Residency.cpp")
  target_link_libraries(studio_surface_residency PRIVATE studio_renderer studio_digest dxgi gdi32 psapi)
  target_compile_definitions(studio_surface_residency PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  set_target_properties(studio_surface_residency PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
endif()
if(STUDIO_CONTRACT_NODE)
  add_test(NAME studio.renderer.stream COMMAND Python3::Interpreter -B "${traceSource}/stream/run.py"
    --node "${STUDIO_CONTRACT_NODE}" --exe "$<TARGET_FILE:studio_surface_stream>"
    --out "${CMAKE_CURRENT_BINARY_DIR}/ray-stream")
  set_tests_properties(studio.renderer.stream PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK}")
  add_test(NAME studio.renderer.rays COMMAND Python3::Interpreter -B "${traceSource}/renderer.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_ray_renderer>" "${CMAKE_CURRENT_BINARY_DIR}/ray-plans")
  set_tests_properties(studio.renderer.rays PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
  add_test(NAME studio.renderer.ray-grid COMMAND Python3::Interpreter -B "${traceSource}/study/run.py"
    --node "${STUDIO_CONTRACT_NODE}" --exe "$<TARGET_FILE:studio_ray_study>"
    --out "${CMAKE_CURRENT_BINARY_DIR}/ray-grid")
  set_tests_properties(studio.renderer.ray-grid PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
  add_test(NAME studio.renderer.hybrid COMMAND Python3::Interpreter -B "${traceSource}/hybrid/run.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_ray_hybrid>" "${CMAKE_CURRENT_BINARY_DIR}/hybrid")
  set_tests_properties(studio.renderer.hybrid PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
  add_test(NAME studio.renderer.ray-shapes COMMAND Python3::Interpreter -B "${traceSource}/shapes/run.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_ray_shapes>" "${CMAKE_CURRENT_BINARY_DIR}/ray-shapes")
  set_tests_properties(studio.renderer.ray-shapes PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
  add_test(NAME studio.renderer.ray-groups COMMAND Python3::Interpreter -B "${traceSource}/groups/run.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_ray_groups>" "${CMAKE_CURRENT_BINARY_DIR}/ray-groups")
  set_tests_properties(studio.renderer.ray-groups PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
