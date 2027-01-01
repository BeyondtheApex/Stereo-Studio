# SPIRV-Reflect ships with the Vulkan SDK. Keep it out of the public ABI.
set(reflection "${SDK}/Source/SPIRV-Reflect")
if(NOT EXISTS "${reflection}/spirv_reflect.c")
  message(FATAL_ERROR "Vulkan SDK SPIRV-Reflect sources missing in ${reflection}")
endif()
add_library(studio_spirv_reflect STATIC "${reflection}/spirv_reflect.c")
target_include_directories(studio_spirv_reflect SYSTEM PUBLIC "${reflection}")

include(tools/GpuGraph.cmake)
add_library(studio_renderer STATIC
  src/gpu/Device.cpp src/gpu/MappedPool.cpp src/gpu/Memory.cpp src/gpu/trace/Pipeline.cpp
  src/gpu/graph/Commands.cpp src/gpu/graph/Resources.cpp src/gpu/graph/RayScene.cpp)
target_link_libraries(studio_renderer PUBLIC studio_gpu_graph)
target_compile_definitions(studio_renderer PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN PRIVATE _CRT_SECURE_NO_WARNINGS)
if(MSVC)
  target_compile_options(studio_renderer PUBLIC /utf-8 /Zc:__cplusplus /permissive- /EHsc /bigobj /Zc:preprocessor)
endif()

include(tools/Compute.cmake)
include(tools/Trace.cmake)
include(tools/TransferStudy.cmake)
include(tools/GeometryStudy.cmake)
include(tools/Renderer.cmake)

add_executable(studio_gpu_uploads "${src}/../tests/gpu/Uploads.cpp")
target_link_libraries(studio_gpu_uploads PRIVATE studio_renderer)
set_target_properties(studio_gpu_uploads PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.gpu.uploads COMMAND studio_gpu_uploads)
set_tests_properties(studio.gpu.uploads PROPERTIES TIMEOUT 50 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
add_executable(studio_gpu_timeline "${src}/../tests/gpu/Timeline.cpp")
target_link_libraries(studio_gpu_timeline PRIVATE studio_renderer)
set_target_properties(studio_gpu_timeline PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.gpu.timeline COMMAND studio_gpu_timeline)
set_tests_properties(studio.gpu.timeline PROPERTIES TIMEOUT 50 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
# The isolated two-fill fixture checks a specific deferred-timeline
# diagnostic. Engine integration tests still reject every layer error.
add_executable(studio_fence_probe "${src}/../tests/gpu/Fence.cpp")
target_link_libraries(studio_fence_probe PRIVATE studio_renderer)
set_target_properties(studio_fence_probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.gpu.fence.diagnostics COMMAND Python3::Interpreter -B
  "${src}/../tests/gpu/fence.py" "$<TARGET_FILE:studio_fence_probe>")
set_tests_properties(studio.gpu.fence.diagnostics PROPERTIES TIMEOUT 75)

# Failure injection deliberately provides its own entry points. Never link
# the Vulkan loader or a renderer object into this test.
add_executable(studio_program_lifetime "${src}/../tests/gpu/ProgramLifetime.cpp")
target_compile_features(studio_program_lifetime PRIVATE cxx_std_23)
target_include_directories(studio_program_lifetime PRIVATE "${src}")
target_link_libraries(studio_program_lifetime PRIVATE Vulkan::Headers)
add_test(NAME studio.gpu.program_lifetime COMMAND studio_program_lifetime)

include(tools/ComponentCheck.cmake)
studio_check_component(renderer studio_compute_check studio_renderer studio_gpu_graph studio_digest)
