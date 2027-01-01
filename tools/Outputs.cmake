# The generated wire types are header-only here. JSON belongs to the runtime
# loader and never reaches the GPU record path.
add_library(studio_output_graph STATIC "${src}/gpu/graph/Outputs.cpp" "${src}/gpu/graph/OutputRoutes.cpp"
  "${src}/gpu/graph/OutputDevice.cpp")
target_link_libraries(studio_output_graph PUBLIC studio_gpu_graph)
add_executable(studio_output_check "${src}/../tests/gpu/Outputs.cpp")
target_link_libraries(studio_output_check PRIVATE studio_output_graph)
add_test(NAME studio.gpu.outputs COMMAND studio_output_check)

if(TARGET studio_runtime AND EXISTS "${src}/main.cpp")
  add_executable(studio_bindings_check "${src}/../tests/gpu/Bindings.cpp")
  target_link_libraries(studio_bindings_check PRIVATE studio_runtime)
  set_target_properties(studio_bindings_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_bindings_check content)
  add_test(NAME studio.gpu.bindings COMMAND studio_bindings_check)
  set_tests_properties(studio.gpu.bindings PROPERTIES TIMEOUT 90)
  if(WIN32)
    add_executable(studio_output_multi_window "${src}/../tests/gpu/MultiWindow.cpp")
    target_link_libraries(studio_output_multi_window PRIVATE studio_outputs)
    set_target_properties(studio_output_multi_window PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
    add_dependencies(studio_output_multi_window content)
    add_test(NAME studio.gpu.multi_window COMMAND studio_output_multi_window)
    set_tests_properties(studio.gpu.multi_window PROPERTIES TIMEOUT 40 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
  endif()
endif()

if(TARGET studio_runtime AND STUDIO_CONTRACT_NODE)
  add_test(NAME studio.authoring.sdk COMMAND "${STUDIO_CONTRACT_NODE}" "${src}/../tests/authoring/sdk.mjs")
  add_test(NAME studio.authoring.styles COMMAND "${STUDIO_CONTRACT_NODE}" "${src}/../tests/authoring/style.mjs")
  add_test(NAME studio.authoring.locations COMMAND "${STUDIO_CONTRACT_NODE}" "${src}/../tests/authoring/locations.mjs")
  add_test(NAME studio.authoring.public COMMAND "${STUDIO_CONTRACT_NODE}" "${src}/../tests/authoring/public.mjs" "$<TARGET_FILE:studio>")
  set_tests_properties(studio.authoring.sdk studio.authoring.styles studio.authoring.locations studio.authoring.public PROPERTIES TIMEOUT 180
      ENVIRONMENT "FRAME_WORK=${STUDIO_WORK}")
  set(outputChecks "${CMAKE_CURRENT_BINARY_DIR}/gpu-cases")
  set(outputTests "${src}/../tests/gpu")
  set(cases)
  foreach(sample mirror tripod xr-mirror xr-tripod split odd reorder reversed different native extra mono sensor encoder
                 window-left window-tripod window-pair shutter-left shutter-tripod scheduled-left scheduled-tripod camera-only camera-fixed camera-progressive camera-event camera-sustained
                 material-base material-live material-reverse material-mono
                 algorithm-base algorithm-tone algorithm-mixed algorithm-all algorithm-second
                 algorithm-filter-none algorithm-filter-all algorithm-filter-one)
    list(APPEND cases "${outputChecks}/${sample}.ir.json")
  endforeach()
  foreach(group auto disabled strict)
    list(APPEND cases "${outputChecks}/camera-${group}/camera-only.ir.json")
  endforeach()
  set(cameraChecks "${outputChecks}")
  set(outputScenes "${outputTests}")
  set(cameraMode)
  set(cameraSources)
  set(cameraVariants)
  if(STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
    set(cameraChecks "${outputChecks}/visual")
    set(outputScenes "${PROJECT_SOURCE_DIR}/tests/runtime/visual")
    set(cameraMode --without-solver)
    set(cameraSources "${outputScenes}/Views.ts" "${outputScenes}/../Visual.ts")
    set(cameraVariants window-pair encoder camera-only camera-fixed camera-progressive camera-event)
    foreach(variant IN LISTS cameraVariants)
      list(APPEND cases "${cameraChecks}/${variant}.ir.json")
    endforeach()
  endif()
  add_custom_command(OUTPUT ${cases}
    COMMAND "${CMAKE_COMMAND}" -E env "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}"
      "${STUDIO_CONTRACT_NODE}" "${outputTests}/cases.mjs" "${outputChecks}" ${cameraMode} ${cameraVariants}
    DEPENDS ${cameraSources} "${outputTests}/cases.mjs" "${outputTests}/Views.ts" "${outputTests}/Algorithms.ts"
      "${outputTests}/Materials.ts" "${src}/../authoring/materials.ts"
      "${src}/../shaders/entries.json" "${src}/../shaders/emission.slang" "${src}/../shaders/surface.slang"
      "${src}/../shaders/core.slang" "${src}/../shaders/pass.slang" "${src}/../shaders/display.slang"
      "${src}/../shaders/style/Math.slangh" "${src}/../shaders/style/Inputs.slangh" "${src}/../shaders/style/Depth.slangh"
      "${src}/../shaders/standard/BRDF.slangh" "${src}/../shaders/style/StageMaterial.slangh"
      "${src}/../shaders/style/StageLighting.slangh"
      "${src}/../shaders/style/material.slang" "${src}/../shaders/style/finish.slang"
      "${src}/../tests/authoring/filters.slang" "${src}/../tests/authoring/programs.ts"
      "${src}/../authoring/style.mjs" ${studioRendererCompiler}
      "${src}/../authoring/stage.ts" "${src}/../authoring/standard/sceneTemplates.ts"
      "${src}/../contracts/generated/gpu.json"
      ${studioSceneSources}
      "${src}/../tests/authoring/filters.ts" "${src}/../authoring/shaders.mjs"
      "${src}/../authoring/build.mjs" "${src}/../authoring/studio.ts"
      "${src}/../authoring/diagnostics.mjs" "${src}/../authoring/locations.ts" "${src}/../authoring/domain.mjs"
      "${src}/../authoring/sdk.ts" "${src}/../authoring/generated/wire.ts"
      "${src}/../authoring/generated/checks.cjs" "${src}/../creation/sets/loft.ts"
    VERBATIM)
  add_custom_target(studio_gpu_cases DEPENDS ${cases})
  add_executable(studio_live_consumers "${outputTests}/LiveConsumers.cpp")
  target_link_libraries(studio_live_consumers PRIVATE studio_runtime)
  set_target_properties(studio_live_consumers PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_live_consumers shaders content studio_gpu_cases)
  if(NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
    foreach(queue shared peer)
      add_test(NAME studio.gpu.consumers_${queue} COMMAND Python3::Interpreter -B
        "${outputTests}/check_consumers.py" "$<TARGET_FILE:studio_live_consumers>"
        "${AppBin}" "${outputChecks}/camera-sustained.ir.json" "${queue}")
      set_tests_properties(studio.gpu.consumers_${queue} PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 77)
    endforeach()
    add_test(NAME studio.gpu.consumer_matrix COMMAND Python3::Interpreter -B
      "${outputTests}/consumer_matrix.py" --player "$<TARGET_FILE:studio>"
      --program "${outputChecks}/encoder.ir.json")
    set_tests_properties(studio.gpu.consumer_matrix PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    if(WIN32 AND STUDIO_NATIVE_FEM_CONTACTS)
      add_test(NAME studio.runtime.control_receipts COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "$<TARGET_FILE:Python3::Interpreter>" -B
        "${PROJECT_SOURCE_DIR}/tests/performance/control_receipts.py" "$<TARGET_FILE:studio>"
        "${STUDIO_CONTRACT_NODE}" "${outputChecks}/camera-sustained.ir.json")
      set_tests_properties(studio.runtime.control_receipts PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE)
    endif()
  endif()
  add_executable(studio_output_integration "${outputTests}/Integration.cpp")
  target_link_libraries(studio_output_integration PRIVATE studio_runtime)
  set_target_properties(studio_output_integration PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_output_integration shaders content studio_gpu_cases)
  add_test(NAME studio.gpu.integration COMMAND studio_output_integration "${AppBin}" "${outputChecks}")
  set_tests_properties(studio.gpu.integration PROPERTIES TIMEOUT 180)
  add_test(NAME studio.gpu.exposure_reload COMMAND Python3::Interpreter -B
    "${outputTests}/check_exposure.py" "$<TARGET_FILE:studio_output_integration>" "${outputChecks}")
  set_tests_properties(studio.gpu.exposure_reload PROPERTIES TIMEOUT 90 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
  add_test(NAME studio.gpu.materials COMMAND studio_output_integration "${AppBin}" "${outputChecks}" --materials)
  set_tests_properties(studio.gpu.materials PROPERTIES TIMEOUT 120 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
  add_test(NAME studio.gpu.algorithms COMMAND studio_output_integration "${AppBin}" "${outputChecks}" --algorithms)
  set_tests_properties(studio.gpu.algorithms PROPERTIES TIMEOUT 180 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
  if(WIN32)
    if(NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
      add_executable(studio_endpoint_windows "${outputTests}/EndpointWindows.cpp")
      target_link_libraries(studio_endpoint_windows PRIVATE studio_outputs)
      set_target_properties(studio_endpoint_windows PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
      add_dependencies(studio_endpoint_windows shaders content studio_gpu_cases)
      add_test(NAME studio.gpu.endpoint_windows COMMAND studio_endpoint_windows "${AppBin}" "${outputChecks}")
      set_tests_properties(studio.gpu.endpoint_windows PROPERTIES TIMEOUT 105 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
    endif()

    add_executable(studio_output_window "${outputTests}/Window.cpp")
    target_link_libraries(studio_output_window PRIVATE studio_outputs studio_image_codecs)
    target_include_directories(studio_output_window PRIVATE "${DEPS}/stb")
    set_target_properties(studio_output_window PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
    add_dependencies(studio_output_window shaders content studio_gpu_cases)
    add_test(NAME studio.gpu.window COMMAND studio_output_window "${AppBin}" "${outputChecks}")
    add_test(NAME studio.gpu.preview COMMAND studio_output_window "${AppBin}" "${outputChecks}" --preview)
    set_tests_properties(studio.gpu.window studio.gpu.preview PROPERTIES TIMEOUT 100 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
    include("${outputTests}/../xr/Runtime.cmake")
    if(STUDIO_CONTRACT_NODE)
      add_executable(studio_render_displays tests/gpu/renderer/Displays.cpp)
      target_link_libraries(studio_render_displays PRIVATE studio_outputs)
      set_target_properties(studio_render_displays PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
      add_dependencies(studio_render_displays studio_xr_sim studio_pass_single studio_submit_d3d12 studio_submit_opaque)
      add_test(NAME studio.renderer.displays COMMAND Python3::Interpreter -B
        "${outputTests}/renderer/displays.py" "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_displays>"
        "${CMAKE_CURRENT_BINARY_DIR}/display-plans" "${studio_xr_manifest}"
        "$<TARGET_FILE:studio_pass_single>" "$<TARGET_FILE:studio_submit_d3d12>" "$<TARGET_FILE:studio_submit_opaque>")
      set_tests_properties(studio.renderer.displays PROPERTIES TIMEOUT 260 ENVIRONMENT
        "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
    endif()
    add_executable(studio_output_xr_window "${outputTests}/WindowXR.cpp")
    target_link_libraries(studio_output_xr_window PRIVATE studio_outputs)
    set_target_properties(studio_output_xr_window PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
    add_dependencies(studio_output_xr_window shaders content studio_gpu_cases studio_xr_sim)
    add_test(NAME studio.gpu.window_xr COMMAND Python3::Interpreter -B
       "${outputTests}/../xr/check_window.py" --native "$<TARGET_FILE:studio_output_xr_window>"
       --cases "${outputChecks}" --runtime "${studio_xr_manifest}")
    set_tests_properties(studio.gpu.window_xr PROPERTIES TIMEOUT 160 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
    if(NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
      add_executable(studio_xr_async "${outputTests}/../xr/Async.cpp")
      target_link_libraries(studio_xr_async PRIVATE studio_outputs)
      set_target_properties(studio_xr_async PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
      add_dependencies(studio_xr_async studio_xr_sim shaders content)
      add_test(NAME studio.xr.async COMMAND Python3::Interpreter -B
        "${outputTests}/../xr/check_async.py" --native "$<TARGET_FILE:studio_xr_async>"
        --player "$<TARGET_FILE:studio>" --runtime "${studio_xr_manifest}")
      add_test(NAME studio.xr.cadence COMMAND Python3::Interpreter -B
        "${outputTests}/../xr/cadence.py" --sustained --player "$<TARGET_FILE:studio>" --runtime "${studio_xr_manifest}")
      set_tests_properties(studio.xr.async studio.xr.cadence PROPERTIES TIMEOUT 180
        ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1;VK_ADD_LAYER_PATH=${SDK}/Bin")
      if(STUDIO_CONTRACT_NODE)
        add_test(NAME studio.xr.controller COMMAND Python3::Interpreter -B
          "${outputTests}/../xr/app_regression.py" --node "${STUDIO_CONTRACT_NODE}"
          --engine "$<TARGET_FILE:studio>" --runtime "${studio_xr_manifest}")
        set_tests_properties(studio.xr.controller PROPERTIES TIMEOUT 180
          ENVIRONMENT "FRAME_WORK=${STUDIO_WORK};VK_LAYER_VALIDATE_SYNC=1;VK_ADD_LAYER_PATH=${SDK}/Bin")
      endif()
    endif()
  endif()
  add_executable(studio_camera_clock "${outputTests}/OutputClock.cpp")
  target_link_libraries(studio_camera_clock PRIVATE studio_runtime)
  set_target_properties(studio_camera_clock PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.camera.clock COMMAND studio_camera_clock)
  add_test(NAME studio.camera.demand COMMAND Python3::Interpreter -B
    "${outputTests}/check_demand.py" --player "$<TARGET_FILE:studio>" --cases "${cameraChecks}" ${cameraMode})
  set_tests_properties(studio.camera.demand PROPERTIES TIMEOUT 240 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
  add_test(NAME studio.camera.cadence COMMAND Python3::Interpreter -B
    "${outputTests}/check_clock.py" --player "$<TARGET_FILE:studio>" --program "${cameraChecks}/encoder.ir.json" ${cameraMode})
  set_tests_properties(studio.camera.cadence PROPERTIES TIMEOUT 180 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
  if(WIN32 AND NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
    add_executable(studio_window_shutter "${outputTests}/ShutterWindow.cpp")
    target_link_libraries(studio_window_shutter PRIVATE studio_outputs)
    set_target_properties(studio_window_shutter PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
    add_dependencies(studio_window_shutter shaders content studio_gpu_cases)
    add_test(NAME studio.runtime.desktop COMMAND studio_window_shutter
      "${AppBin}" --desktop "${CMAKE_CURRENT_BINARY_DIR}/desktop-input.jsonl")
    set_tests_properties(studio.runtime.desktop PROPERTIES TIMEOUT 90 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
    add_test(NAME studio.gpu.window_trace COMMAND Python3::Interpreter -B
      "${outputTests}/check_timeline.py" --desktop "$<TARGET_FILE:studio_window_shutter>")
    set_tests_properties(studio.gpu.window_trace PROPERTIES TIMEOUT 100 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
    if(STUDIO_CONTRACT_NODE AND EXISTS "${SDK}/Bin/VkLayer_api_dump.json")
      add_test(NAME studio.gpu.submissions COMMAND Python3::Interpreter -B
        "${outputTests}/submission_audit.py" --bin "$<TARGET_FILE_DIR:studio>" --node "${STUDIO_CONTRACT_NODE}")
      set_tests_properties(studio.gpu.submissions PROPERTIES TIMEOUT 320
        ENVIRONMENT "VK_ADD_LAYER_PATH=${SDK}/Bin;FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK}")
    endif()
    add_test(NAME studio.gpu.shutter COMMAND Python3::Interpreter -B
      "${outputTests}/check_shutter.py" --native "$<TARGET_FILE:studio_window_shutter>" --cases "${outputChecks}")
    add_test(NAME studio.gpu.shutter_progressive COMMAND Python3::Interpreter -B
      "${outputTests}/check_shutter.py" --native "$<TARGET_FILE:studio_window_shutter>" --cases "${outputChecks}" --progressive)
    set_tests_properties(studio.gpu.shutter studio.gpu.shutter_progressive PROPERTIES TIMEOUT 240 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
  endif()
  add_test(NAME studio.gpu.writers COMMAND Python3::Interpreter -B
    "${outputTests}/check_writers.py" --node "${STUDIO_CONTRACT_NODE}" --player "$<TARGET_FILE:studio>")
  set_tests_properties(studio.gpu.writers PROPERTIES TIMEOUT 300 ENVIRONMENT
    "VK_LAYER_VALIDATE_SYNC=1;FRAME_WORK=${STUDIO_WORK};STUDIO_TEST_SCENES=${outputScenes}")
  add_test(NAME studio.gpu.planes COMMAND Python3::Interpreter -B
    "${outputTests}/check_planes.py" --node "${STUDIO_CONTRACT_NODE}" --player "$<TARGET_FILE:studio>")
  add_test(NAME studio.gpu.frozen_views COMMAND Python3::Interpreter -B
    "${outputTests}/check_planes.py" --node "${STUDIO_CONTRACT_NODE}" --player "$<TARGET_FILE:studio>" --views)
  set_tests_properties(studio.gpu.planes studio.gpu.frozen_views PROPERTIES TIMEOUT 360 ENVIRONMENT
    "VK_LAYER_VALIDATE_SYNC=1;FRAME_WORK=${STUDIO_WORK};STUDIO_TEST_SCENES=${outputScenes}")
  if(NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
    add_test(NAME studio.gpu.scheduled COMMAND Python3::Interpreter -B
      "${outputTests}/check_scheduled.py" --player "$<TARGET_FILE:studio>" --cases "${outputChecks}")
    set_tests_properties(studio.gpu.scheduled PROPERTIES TIMEOUT 300 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
    add_executable(studio_frozen_camera "${outputTests}/FrozenCamera.cpp")
    target_link_libraries(studio_frozen_camera PRIVATE studio_runtime)
    set_target_properties(studio_frozen_camera PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
    add_dependencies(studio_frozen_camera shaders content studio_gpu_cases)
    add_test(NAME studio.gpu.frozen COMMAND Python3::Interpreter -B
      "${outputTests}/check_frozen.py" --native "$<TARGET_FILE:studio_frozen_camera>" --cases "${outputChecks}")
    add_test(NAME studio.gpu.frozen_mixed COMMAND Python3::Interpreter -B
      "${outputTests}/check_frozen.py" --native "$<TARGET_FILE:studio_frozen_camera>" --cases "${outputChecks}" --mixed)
    add_test(NAME studio.gpu.frozen_routes COMMAND Python3::Interpreter -B
      "${outputTests}/check_frozen.py" --native "$<TARGET_FILE:studio_frozen_camera>" --cases "${outputChecks}" --routes)
    add_test(NAME studio.gpu.frozen_cutout COMMAND Python3::Interpreter -B
      "${outputTests}/check_cutout.py" --native "$<TARGET_FILE:studio_frozen_camera>" --cases "${outputChecks}")
    add_test(NAME studio.gpu.camera_cost COMMAND Python3::Interpreter -B
      "${outputTests}/check_camera_cost.py" --native "$<TARGET_FILE:studio_frozen_camera>" --cases "${outputChecks}")
    set_tests_properties(studio.gpu.camera_cost PROPERTIES TIMEOUT 240)
    set_tests_properties(studio.gpu.frozen studio.gpu.frozen_mixed studio.gpu.frozen_routes studio.gpu.frozen_cutout PROPERTIES TIMEOUT 120 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
    add_test(NAME studio.compute.frozen COMMAND Python3::Interpreter -B
      "${src}/../tests/compute/frozen.py" --native "$<TARGET_FILE:studio_frozen_camera>"
      --node "${STUDIO_CONTRACT_NODE}" --cases "${outputChecks}")
    set_tests_properties(studio.compute.frozen PROPERTIES TIMEOUT 360 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
  endif()
  add_executable(studio_deferred_output "${outputTests}/DeferredOutput.cpp")
  target_link_libraries(studio_deferred_output PRIVATE studio_runtime)
  set_target_properties(studio_deferred_output PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_deferred_output shaders content studio_gpu_cases)
  add_test(NAME studio.gpu.deferred COMMAND Python3::Interpreter -B
    "${outputTests}/check_deferred.py" --native "$<TARGET_FILE:studio_deferred_output>"
    --player "$<TARGET_FILE:studio>" --cases "${cameraChecks}")
  set_tests_properties(studio.gpu.deferred PROPERTIES TIMEOUT 240 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
endif()

if(TARGET studio_runtime AND TARGET studio_gpu_cases AND NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
  add_executable(studio_view_inputs "${src}/../tests/gpu/compute/ViewInputs.cpp")
  target_link_libraries(studio_view_inputs PRIVATE studio_runtime)
  set_target_properties(studio_view_inputs PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_view_inputs studio_gpu_cases studio)
  add_test(NAME studio.compute.projections COMMAND "${CMAKE_COMMAND}" -E env
    "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "$<TARGET_FILE:Python3::Interpreter>" -B
    "${src}/../tests/compute/projections.py" --player "$<TARGET_FILE:studio>"
    --native "$<TARGET_FILE:studio_view_inputs>" --node "${STUDIO_CONTRACT_NODE}" --cases "${outputChecks}")
  set_tests_properties(studio.compute.projections PROPERTIES TIMEOUT 240 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
endif()
