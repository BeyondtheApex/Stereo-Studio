add_library(studio_contracts STATIC src/contracts/generated/OutputsJson.cpp)
target_compile_features(studio_contracts PUBLIC cxx_std_23)
target_include_directories(studio_contracts PUBLIC "${src}")
target_link_libraries(studio_contracts PUBLIC studio_json)
if(MSVC)
  target_compile_options(studio_contracts PRIVATE /utf-8 /Zc:__cplusplus /permissive- /EHsc /bigobj /Zc:preprocessor /W4)
endif()
# Committed bindings support offline native builds. When Node is present, also
# reject stale generated headers before compiling any contract consumer.
if(STUDIO_CONTRACT_NODE)
  add_custom_target(studio_check_bindings
    COMMAND "${STUDIO_CONTRACT_NODE}" "${PROJECT_SOURCE_DIR}/contracts/check.mjs"
    COMMENT "Checking data contract fingerprints (offline)" VERBATIM)
  add_dependencies(studio_contracts studio_check_bindings)
endif()
add_library(studio_assets STATIC src/assets/Inputs.cpp)
target_compile_features(studio_assets PUBLIC cxx_std_23)
target_include_directories(studio_assets PUBLIC "${src}")
target_compile_definitions(studio_assets PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(studio_assets PRIVATE studio_digest bcrypt)
if(MSVC)
  target_compile_options(studio_assets PRIVATE /utf-8 /W4 /Zc:__cplusplus /permissive- /EHsc)
endif()
add_subdirectory(src/character)
add_subdirectory(src/capture)
add_subdirectory(src/physics)
add_library(studio_control STATIC
  src/runtime/control/Pipe.cpp src/runtime/control/Protocol.cpp src/runtime/control/Bus.cpp src/runtime/Mailbox.cpp)
target_link_libraries(studio_control PUBLIC studio_runtime_core studio_contracts PRIVATE advapi32)
target_compile_definitions(studio_control PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
# Runtime and Renderer are independently buildable. These consumers are the
# only layers that lower the composite application plan to the common GPU graph.
add_library(studio_compute_program STATIC
  src/bridge/compute/Asset.cpp src/bridge/compute/Reflection.cpp
  src/bridge/compute/Execution.cpp src/bridge/compute/Temporal.cpp)
target_link_libraries(studio_compute_program PUBLIC studio_renderer studio_contracts studio_output_graph glm::glm
  PRIVATE studio_spirv_reflect)
target_compile_definitions(studio_compute_program PUBLIC GLM_FORCE_DEPTH_ZERO_TO_ONE PRIVATE _CRT_SECURE_NO_WARNINGS)
target_include_directories(studio_compute_program PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

add_library(studio_image_codecs STATIC src/assets/ImageCodecs.cpp)
target_include_directories(studio_image_codecs PRIVATE "${DEPS}/stb")
target_compile_definitions(studio_image_codecs PRIVATE _CRT_SECURE_NO_WARNINGS)
add_library(studio_scene_rendering STATIC
  src/bridge/scene/SceneRenderer.cpp src/bridge/scene/ExposurePass.cpp
  src/bridge/scene/Stage.cpp src/bridge/scene/DeferredOutput.cpp
  src/bridge/SharedInputs.cpp src/bridge/SamplePass.cpp)
target_include_directories(studio_scene_rendering PRIVATE "${DEPS}/stb")
target_compile_definitions(studio_scene_rendering PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(studio_scene_rendering PUBLIC studio_runtime_core studio_compute_program
  studio_scene_shaders studio_physics studio_character studio_capture studio_assets PRIVATE studio_image_codecs)
if(WIN32)
  target_sources(studio_scene_rendering PRIVATE src/gpu/interop/SharedBuffer.cpp)
endif()

add_library(studio_runtime STATIC
  src/runtime/control/Tape.cpp
  src/runtime/devices/Intent.cpp src/runtime/devices/Extensions.cpp
  src/runtime/HostInterval.cpp src/runtime/Program.cpp src/runtime/FilterPlan.cpp src/runtime/Contact.cpp src/runtime/Direction.cpp src/runtime/World.cpp src/runtime/Sequence.cpp src/runtime/Exposure.cpp src/runtime/ShaderBundle.cpp src/runtime/Compute.cpp)
target_compile_features(studio_runtime PUBLIC cxx_std_23)
target_include_directories(studio_runtime PUBLIC "${src}" PRIVATE "${DEPS}/stb" "${DEPS}/json/single_include")
target_compile_definitions(studio_runtime PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN GLM_FORCE_DEPTH_ZERO_TO_ONE
     _CRT_SECURE_NO_WARNINGS)
target_link_libraries(studio_runtime PUBLIC studio_control studio_scene_rendering user32 shell32 ole32 comdlg32)
if(MSVC)
  target_compile_options(studio_runtime PUBLIC /utf-8 /Zc:__cplusplus /permissive- /EHsc /bigobj /Zc:preprocessor)
endif()
# Only the interactive host and tests exercising physical targets link the
# window and headset SDKs. A direct studio_runtime consumer needs neither.
add_library(studio_outputs STATIC src/host/Window.cpp src/host/Outputs.cpp src/host/Targets.cpp src/host/Desktop.cpp src/xr/XrHost.cpp)
target_link_libraries(studio_outputs PUBLIC studio_runtime "${SDK}/Lib/SDL3.lib" OpenXR::openxr_loader)
target_compile_definitions(studio_outputs PRIVATE XR_USE_GRAPHICS_API_VULKAN XR_USE_PLATFORM_WIN32)
include(tools/Bridge.cmake)
include(tools/CharacterBridge.cmake)
# The application SDK is compiled as a single public surface. Scene
# samples, the embedded sampler and command-line checks share its inputs.
set(studioSceneSources
  "${src}/../authoring/scene/assets.ts"
  "${src}/../authoring/scene/camera-sensor.ts"
  "${src}/../authoring/scene/camera.ts"
  "${src}/../authoring/scene/drives.ts"
  "${src}/../authoring/scene/filters.ts"
  "${src}/../authoring/scene/graph.ts"
  "${src}/../authoring/scene/lens.ts"
  "${src}/../authoring/scene/optics.ts"
  "${src}/../authoring/scene/performance.ts"
  "${src}/../authoring/scene/programs.ts"
  "${src}/../authoring/scene/raster.ts"
  "${src}/../authoring/scene/recording.ts"
  "${src}/../authoring/scene/sequence.ts"
  "${src}/../authoring/scene/shading.ts"
  "${src}/../authoring/scene/shutter.ts"
  "${src}/../authoring/scene/tracks.ts"
  "${src}/../authoring/scene/validate.ts"
  "${src}/../authoring/scene/world.ts"
)
# Loaded by build.mjs for every scene and compute preset, including
# --embed-sampling. Changes must invalidate all offline readers together.
set(studioRendererCompiler
  "${src}/../authoring/renderer-build.mjs"
  "${src}/../authoring/slang-tools.mjs"
  "${src}/../authoring/template-interface.mjs"
  "${src}/../authoring/record-layout.mjs"
  "${src}/../authoring/mesh-interface.mjs"
  "${src}/../authoring/trace-interface.mjs"
  "${src}/../contracts/generated/renderer.schema.json"
)
include(tools/RuntimeGraph.cmake)
include(tools/ComputeProgram.cmake)
include(tools/Outputs.cmake)
include(tools/Entities.cmake)
target_link_libraries(studio_runtime PRIVATE advapi32)
add_subdirectory(tests/jobs)
add_subdirectory(tests/contracts)
add_test(NAME studio.runtime.workloads COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/performance/test_workloads.py")
add_test(NAME studio.runtime.paired COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/performance/test_paired.py")
add_test(NAME studio.runtime.trends COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/performance/test_trends.py")
add_test(NAME studio.runtime.frame_peaks COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/performance/test_frame_peaks.py")
add_test(NAME studio.runtime.animation_traffic COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/performance/test_animation_views.py")
add_test(NAME studio.runtime.performance_components COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/performance/test_components.py")
add_test(NAME studio.runtime.host COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/performance/test_host.py")
add_test(NAME studio.runtime.realtime_cost COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/performance/test_realtime_cost.py")
add_test(NAME studio.runtime.step_trace COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/performance/test_step_trace.py")
add_test(NAME studio.runtime.timeline COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/performance/test_timeline.py")
include(tools/Shaders.cmake)
find_program(STUDIO_SPIRV_CROSS NAMES spirv-cross HINTS "${SDK}/Bin")
if(STUDIO_SPIRV_CROSS)
  add_dependencies(studio_contract_checks shaders)
  add_test(NAME studio.contracts.spirv COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/contracts/gpu_layout.py"
    --spv "${SPVDIR}" --cross "${STUDIO_SPIRV_CROSS}" --slangc "${SLANGC}" --val "${VAL}")
else()
  message(STATUS "SPIRV-Cross missing, binary layout test unavailable")
endif()
if(EXISTS "${src}/main.cpp")
  include(tools/Player.cmake)
  if(STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
    set(_submission_cases inactive)
    set(_compute_scenes "${PROJECT_SOURCE_DIR}/tests/runtime/visual")
  else()
    set(_submission_cases shutter paused inactive)
    set(_compute_scenes "${PROJECT_SOURCE_DIR}/tests/compute")
  endif()
  if(STUDIO_NATIVE_FEM_CONTACTS)
    list(APPEND _submission_cases mixed)
  endif()
  set(_submission_authoring)
  if(STUDIO_CONTRACT_NODE)
    set(_submission_authoring --node "${STUDIO_CONTRACT_NODE}")
  endif()
  if(STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
    list(APPEND _submission_authoring --without-solver)
  endif()
  add_test(NAME studio.physics.scheduled_samples COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/physics/simulation.py"
    --studio "$<TARGET_FILE:studio>" ${_submission_authoring} --cases ${_submission_cases})
  set_tests_properties(studio.physics.scheduled_samples PROPERTIES TIMEOUT 180
    ENVIRONMENT "VK_ADD_LAYER_PATH=${SDK}/Bin;VULKAN_SDK=${SDK};FRAME_WORK=${STUDIO_WORK}")
  # The checked-in performance world has hand physics. Keep its cast, clip
  # data and authored motion in a second fixture for the excluded build.
  if(STUDIO_PHYSICS_PROVIDER STREQUAL "NONE" AND STUDIO_CONTRACT_NODE)
    set(_visual_performance "${CMAKE_CURRENT_BINARY_DIR}/visual-performance.ir.json")
    add_test(NAME studio.entities.visual_program COMMAND "${CMAKE_COMMAND}" -E env
      "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "STUDIO_AUTHORING_OFFLINE=1"
      "${STUDIO_CONTRACT_NODE}" "${PROJECT_SOURCE_DIR}/authoring/build.mjs"
      "${PROJECT_SOURCE_DIR}/tests/runtime/visual/performance.ts" --out "${_visual_performance}")
    set_tests_properties(studio.entities.visual_program PROPERTIES FIXTURES_SETUP visualPerformance TIMEOUT 120)
  endif()
  if(STUDIO_CONTRACT_NODE OR NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
    add_test(NAME studio.entities.asset_reload COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/entities/asset_reload.py" --player "$<TARGET_FILE:studio>" --check-buffers)
    add_test(NAME studio.entities.texture_reload COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/entities/texture_reload.py" --player "$<TARGET_FILE:studio>")
    add_test(NAME studio.entities.texture_views COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/entities/texture_reload.py" --player "$<TARGET_FILE:studio>" --split color)
    add_test(NAME studio.entities.texture_views_linear COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/entities/texture_reload.py" --player "$<TARGET_FILE:studio>" --split linear --workers 0)
    add_test(NAME studio.entities.stage_reload COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/entities/stage_reload.py" --player "$<TARGET_FILE:studio>")
    set_tests_properties(studio.entities.asset_reload studio.entities.texture_reload
                         studio.entities.texture_views studio.entities.texture_views_linear studio.entities.stage_reload
        PROPERTIES TIMEOUT 120 ENVIRONMENT "VK_ADD_LAYER_PATH=${SDK}/Bin")
  endif()
  if(STUDIO_CONTRACT_NODE)
    function(studio_compute_test name script timeout)
      add_test(NAME studio.compute.${name} COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}"
        "STUDIO_TEST_SCENES=${_compute_scenes}"
        "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/compute/${script}.py"
        --player "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}")
      set_tests_properties(studio.compute.${name} PROPERTIES TIMEOUT ${timeout})
    endfunction()
    studio_compute_test(public playback 180)
    studio_compute_test(graphics graphics 240)
    if(NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
      studio_compute_test(physics physical 300)
      studio_compute_test(publications publications 180)
      studio_compute_test(presentation presentation 240)
      studio_compute_test(reload reload 240)
    endif()
    studio_compute_test(constants constant_edits 240)
    studio_compute_test(batches batches 240)
    studio_compute_test(images images 240)
    studio_compute_test(visibility visibility 240)
    studio_compute_test(packed packed 240)
    studio_compute_test(outputs output_edits 240)
    add_test(NAME studio.runtime.clip_boundaries COMMAND "${CMAKE_COMMAND}" -E env
      "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
      "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/clip_boundaries.py"
      --studio "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}")
    set_tests_properties(studio.runtime.clip_boundaries PROPERTIES TIMEOUT 180)
    if(STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
      set(_visual_cases studio.entities.asset_reload studio.entities.texture_reload
                         studio.entities.texture_views studio.entities.texture_views_linear
                        studio.entities.stage_reload studio.runtime.clip_boundaries)
      set_tests_properties(${_visual_cases} PROPERTIES FIXTURES_REQUIRED visualPerformance)
      set_property(TEST ${_visual_cases} APPEND PROPERTY ENVIRONMENT "STUDIO_TEST_PERFORMANCE=${_visual_performance}")
    endif()
    if(NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
      add_test(NAME studio.runtime.handover COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
        "STUDIO_AUTHORING_OFFLINE=1" "VK_LAYER_VALIDATE_SYNC=1"
        "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/handover.py"
        --studio "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}")
      set_tests_properties(studio.runtime.handover PROPERTIES TIMEOUT 240)
      add_test(NAME studio.runtime.handover_mix COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
        "STUDIO_AUTHORING_OFFLINE=1" "VK_LAYER_VALIDATE_SYNC=1"
        "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/handover.py"
        --mixed --studio "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}")
      set_tests_properties(studio.runtime.handover_mix PROPERTIES TIMEOUT 240)
      add_test(NAME studio.runtime.reach COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
        "STUDIO_AUTHORING_OFFLINE=1" "VK_LAYER_VALIDATE_SYNC=1"
        "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/reach.py"
        --studio "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}")
      set_tests_properties(studio.runtime.reach PROPERTIES TIMEOUT 180)
      add_test(NAME studio.runtime.expression_swap COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
        "STUDIO_AUTHORING_OFFLINE=1" "VK_LAYER_VALIDATE_SYNC=1"
        "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/expression_swap.py"
        --studio "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}")
      set_tests_properties(studio.runtime.expression_swap PROPERTIES TIMEOUT 120)
    endif()
    add_test(NAME studio.runtime.control_ipc COMMAND "${CMAKE_COMMAND}" -E env
      "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
      "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/control_ipc.py"
      --player "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}" --provider "${STUDIO_PHYSICS_PROVIDER}")
    set_tests_properties(studio.runtime.control_ipc PROPERTIES TIMEOUT 120)
    if(NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
      add_test(NAME studio.runtime.process_inputs COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
        "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/process_inputs.py"
        --player "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}")
      set_tests_properties(studio.runtime.process_inputs PROPERTIES TIMEOUT 180)
      add_test(NAME studio.runtime.realtime_playback COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
        "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/realtime.py"
        --player "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}")
      set_tests_properties(studio.runtime.realtime_playback PROPERTIES TIMEOUT 180)
      if(STUDIO_NATIVE_FEM_CONTACTS)
        add_test(NAME studio.runtime.realtime_preparation COMMAND "${CMAKE_COMMAND}" -E env
          "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
          "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/realtime.py"
          --player "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}" --mixed-startup)
        set_tests_properties(studio.runtime.realtime_preparation PROPERTIES TIMEOUT 180)
      endif()
      add_executable(studio_catchup_check tests/runtime/CatchUp.cpp)
      target_link_libraries(studio_catchup_check PRIVATE studio_runtime)
      set_target_properties(studio_catchup_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
      add_dependencies(studio_catchup_check content shaders)
      add_test(NAME studio.runtime.interval COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
        "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/interval.py"
        --player "$<TARGET_FILE:studio>" --gap "$<TARGET_FILE:studio_catchup_check>" --node "${STUDIO_CONTRACT_NODE}")
      set_tests_properties(studio.runtime.interval PROPERTIES TIMEOUT 240)
    endif()
    add_test(NAME studio.runtime.startup_playback COMMAND "${CMAKE_COMMAND}" -E env
      "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
      "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/startup.py"
      --player "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}" --provider "${STUDIO_PHYSICS_PROVIDER}")
    set_tests_properties(studio.runtime.startup_playback PROPERTIES TIMEOUT 180)
    add_test(NAME studio.runtime.launch_modes COMMAND "${CMAKE_COMMAND}" -E env
      "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
      "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/launch.py"
      --player "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}" --provider "${STUDIO_PHYSICS_PROVIDER}")
    set_tests_properties(studio.runtime.launch_modes PROPERTIES TIMEOUT 120)
    if(NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
      set(boundary_surfaces)
      if(TARGET studio_surface_check)
        list(APPEND boundary_surfaces --hidden "$<TARGET_FILE:studio_surface_check>" --runtime "${studio_xr_manifest}")
      endif()
      add_test(NAME studio.runtime.loop_boundaries COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
        "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/integration/loop_boundaries.py"
        --player "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}" ${boundary_surfaces})
      set_tests_properties(studio.runtime.loop_boundaries PROPERTIES TIMEOUT 180)
      add_test(NAME studio.entities.behavior_playback COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
        "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/entities/behavior_playback.py"
        --player "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}")
      set_tests_properties(studio.entities.behavior_playback PROPERTIES TIMEOUT 180)
    endif()
    if(WIN32 AND CMAKE_BUILD_TYPE STREQUAL "Release")
      add_test(NAME studio.compute.bundle COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}"
        "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/bundle/compute.py"
        --bin "$<TARGET_FILE_DIR:studio>" ${_submission_authoring})
      set_tests_properties(studio.compute.bundle PROPERTIES TIMEOUT 240)
      add_test(NAME studio.compute.package_checks COMMAND "${CMAKE_COMMAND}" -E env
        "STUDIO_BUNDLE_BIN=$<TARGET_FILE_DIR:studio>" "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}"
        "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/bundle/test_bundle.py")
      set_tests_properties(studio.compute.package_checks PROPERTIES TIMEOUT 120)
    endif()
  endif()
  add_executable(studio_program_cost tests/architecture/ProgramCost.cpp)
  target_link_libraries(studio_program_cost PRIVATE studio_runtime)
  set_target_properties(studio_program_cost PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_program_cost content)
  add_test(NAME studio.runtime.sampling COMMAND studio_program_cost "${CMAKE_CURRENT_SOURCE_DIR}/creation/tidelight.ir.json")
  add_executable(studio_program_check tests/runtime/ProgramSource.cpp)
  target_link_libraries(studio_program_check PRIVATE studio_runtime)
  set_target_properties(studio_program_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_program_check content)
  add_test(NAME studio.runtime.source COMMAND studio_program_check "${CMAKE_CURRENT_SOURCE_DIR}/authoring/studio.ir.json")
  add_executable(studio_solid_check tests/runtime/SolidAudit.cpp)
  target_link_libraries(studio_solid_check PRIVATE studio_runtime)
  set_target_properties(studio_solid_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.runtime.solids COMMAND studio_solid_check)
  add_executable(studio_contact_area tests/runtime/ContactArea.cpp)
  target_link_libraries(studio_contact_area PRIVATE studio_runtime)
  set_target_properties(studio_contact_area PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.runtime.area COMMAND studio_contact_area)
  add_executable(studio_launch_options tests/runtime/Launch.cpp)
  target_link_libraries(studio_launch_options PRIVATE studio_runtime)
  set_target_properties(studio_launch_options PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.runtime.launch COMMAND studio_launch_options)
  add_executable(studio_control_options tests/runtime/Control.cpp)
  target_link_libraries(studio_control_options PRIVATE studio_runtime)
  set_target_properties(studio_control_options PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.runtime.control COMMAND studio_control_options)
  add_executable(studio_runtime_clock_options tests/runtime/Startup.cpp)
  target_link_libraries(studio_runtime_clock_options PRIVATE studio_contracts)
  set_target_properties(studio_runtime_clock_options PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.runtime.startup COMMAND studio_runtime_clock_options)
  add_executable(studio_publications tests/runtime/Publications.cpp)
  target_link_libraries(studio_publications PRIVATE studio_gpu_graph)
  set_target_properties(studio_publications PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.runtime.publications COMMAND studio_publications)
  add_executable(studio_metric_writer tests/runtime/MetricWriter.cpp)
  target_link_libraries(studio_metric_writer PRIVATE studio_runtime)
  set_target_properties(studio_metric_writer PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.runtime.metric_writer COMMAND studio_metric_writer)
  set_tests_properties(studio.runtime.metric_writer PROPERTIES TIMEOUT 30)
  add_executable(studio_host_interval tests/runtime/HostInterval.cpp)
  target_link_libraries(studio_host_interval PRIVATE studio_runtime)
  add_test(NAME studio.runtime.host_interval COMMAND studio_host_interval)
  add_executable(studio_clock_check tests/runtime/Clocks.cpp)
  target_link_libraries(studio_clock_check PRIVATE studio_runtime)
  set_target_properties(studio_clock_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_clock_check content)
  add_test(NAME studio.runtime.clocks COMMAND studio_clock_check "${CMAKE_CURRENT_SOURCE_DIR}/creation/relay.ir.json")
endif()

