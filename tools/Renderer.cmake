# Cold asset checks are shared with the player. No scene or media decoder.
add_library(studio_digest STATIC src/core/Digest.cpp)
target_compile_features(studio_digest PUBLIC cxx_std_23)
target_compile_definitions(studio_digest PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(studio_digest PRIVATE bcrypt)
target_link_libraries(studio_renderer PRIVATE studio_digest studio_json studio_spirv_reflect)
target_sources(studio_renderer PRIVATE
  src/core/Words.cpp
  src/renderer/Plan.cpp
  src/renderer/modules/PassPlan.cpp
  src/renderer/modules/PassSet.cpp
  src/renderer/Pipeline.cpp
  src/renderer/PipelineCache.cpp
  src/renderer/Command.cpp
  src/renderer/Executor.cpp
  src/renderer/Inspection.cpp
  src/renderer/Surface.cpp
  src/renderer/Table.cpp
  src/renderer/TextureStream.cpp
  src/renderer/Session.cpp
  src/contracts/generated/RendererIRJson.cpp)

add_executable(studio_render_plan tests/gpu/renderer/Execute.cpp tests/gpu/renderer/Diagnostics.cpp)
target_link_libraries(studio_render_plan PRIVATE studio_renderer studio_json)
set_target_properties(studio_render_plan PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_executable(studio_render_session tests/gpu/renderer/Clocked.cpp)
target_link_libraries(studio_render_session PRIVATE studio_renderer)
set_target_properties(studio_render_session PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_executable(studio_render_coverage tests/gpu/renderer/Coverage.cpp)
target_link_libraries(studio_render_coverage PRIVATE studio_renderer)
set_target_properties(studio_render_coverage PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_executable(studio_render_surface tests/gpu/renderer/Surface.cpp)
target_link_libraries(studio_render_surface PRIVATE studio_renderer)
set_target_properties(studio_render_surface PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
if(STUDIO_CONTRACT_NODE)
  set(rendererCases "${PROJECT_SOURCE_DIR}/tests/gpu/renderer")
  set(rendererPrograms "${CMAKE_CURRENT_BINARY_DIR}/render-plans")
  add_test(NAME studio.renderer.plans COMMAND Python3::Interpreter -B "${rendererCases}/plans.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_plan>" "${rendererPrograms}")
  add_test(NAME studio.renderer.session COMMAND Python3::Interpreter -B "${rendererCases}/session.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_session>" "${CMAKE_CURRENT_BINARY_DIR}/session-plans")
  add_test(NAME studio.renderer.surface COMMAND Python3::Interpreter -B "${rendererCases}/surface.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_surface>" "${CMAKE_CURRENT_BINARY_DIR}/surface-plans")
  add_test(NAME studio.renderer.coverage COMMAND Python3::Interpreter -B "${rendererCases}/surface.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_coverage>" "${CMAKE_CURRENT_BINARY_DIR}/coverage-plans" Coverage)
  set_tests_properties(studio.renderer.plans studio.renderer.session studio.renderer.surface studio.renderer.coverage PROPERTIES TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/Standard.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/Images.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/SceneShaders.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/RenderModules.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/ExternalPass.cmake")
