# Both host-side tests and the released executable link the same admission,
# scheduling and presentation code. Only the entry point supplies host policy.
add_library(studio_player STATIC src/runtime/Player.cpp src/host/RenderProgram.cpp src/host/RenderReload.cpp
  src/host/bindings/File.cpp src/host/bindings/Runtime.cpp src/host/bindings/Cast.cpp src/host/bindings/Physics.cpp
  src/host/bindings/Images.cpp)
target_link_libraries(studio_player PUBLIC studio_outputs PRIVATE studio_character_bridge studio_solver_bridge)
add_executable(studio src/main.cpp)
target_link_libraries(studio PRIVATE studio_player)
set_target_properties(studio PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_dependencies(studio shaders studio_inspect)
if(MSVC)
  target_compile_options(studio_player PRIVATE /W4 /utf-8 /Zc:__cplusplus /EHsc /permissive-)
  target_compile_options(studio PRIVATE /W4 /utf-8 /Zc:__cplusplus /EHsc /permissive-)
endif()
set(CONTENT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
add_custom_target(content
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${AppBin}/authoring"
  COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different "${CONTENT_ROOT}/assets" "${AppBin}/assets"
  COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different "${CONTENT_ROOT}/shaders" "${AppBin}/shaders"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${runtime_dlls} "${SDK}/Bin/SDL3.dll" "${AppBin}/"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CONTENT_ROOT}/authoring/studio.ir.json" "${CONTENT_ROOT}/authoring/motion.ir.json" "${CONTENT_ROOT}/authoring/performance.ir.json" "${AppBin}/authoring/"
  VERBATIM)
if(TARGET studio_physx)
  # Restore the full runtime payload even if only the bin folder was cleaned.
  add_dependencies(content studio_physx)
  add_custom_command(TARGET content POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different
    "$<TARGET_FILE:studio_physx>" "${AppBin}/" VERBATIM)
endif()
add_dependencies(studio content)

if(STUDIO_CONTRACT_NODE)
  add_test(NAME studio.renderer.player COMMAND Python3::Interpreter -B
    "${CONTENT_ROOT}/tests/gpu/renderer/player.py" "${STUDIO_CONTRACT_NODE}"
    "$<TARGET_FILE:studio>" "${CMAKE_CURRENT_BINARY_DIR}/player-plans")
  set_tests_properties(studio.renderer.player PROPERTIES TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
if(TARGET studio_provider_check)
  add_test(NAME studio.physics.install COMMAND Python3::Interpreter -B -X utf8
    "${CONTENT_ROOT}/tests/physics/provider_install.py"
    --mode "${STUDIO_PHYSICS_PROVIDER}" --player "$<TARGET_FILE:studio>"
    --work "${STUDIO_WORK}" --sdk "${SDK}" --provider-check "$<TARGET_FILE:studio_provider_check>")
  set_tests_properties(studio.physics.install PROPERTIES TIMEOUT 260)
endif()

if(WIN32 AND STUDIO_CONTRACT_NODE)
  add_executable(studio_player_sources tests/bridge/PlayerSources.cpp)
  target_link_libraries(studio_player_sources PRIVATE studio_player)
  set_target_properties(studio_player_sources PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_player_sources content studio_xr_sim)
  add_test(NAME studio.bridge.player_sources COMMAND Python3::Interpreter -B
    "${CONTENT_ROOT}/tests/bridge/player_sources.py" "${STUDIO_CONTRACT_NODE}"
    "$<TARGET_FILE:studio_player_sources>" "${CMAKE_CURRENT_BINARY_DIR}/player-sources" "${studio_xr_manifest}")
  set_tests_properties(studio.bridge.player_sources PROPERTIES TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
  add_executable(studio_surface_check src/main.cpp)
  target_link_libraries(studio_surface_check PRIVATE studio_player)
  target_compile_definitions(studio_surface_check PRIVATE STUDIO_TEST_HIDDEN_WINDOW=1)
  set_target_properties(studio_surface_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_surface_check shaders content studio_xr_sim)
  add_test(NAME studio.renderer.windows COMMAND Python3::Interpreter -B
    "${CONTENT_ROOT}/tests/gpu/renderer/window_player.py" "${STUDIO_CONTRACT_NODE}"
    "$<TARGET_FILE:studio_surface_check>" "${CMAKE_CURRENT_BINARY_DIR}/player-windows" "${studio_xr_manifest}")
  set_tests_properties(studio.renderer.windows PROPERTIES TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()

include(tools/Native.cmake)
include(tools/launcher/Launcher.cmake)

if(TARGET studio_character_inputs AND STUDIO_CONTRACT_NODE)
  add_executable(studio_external_actor tests/bridge/characters/External.cpp)
  target_link_libraries(studio_external_actor PRIVATE studio_player)
  set_target_properties(studio_external_actor PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_external_actor content)
  set(checkDevicePhysical)
  if(TARGET studio_physics_check)
    set(checkDevicePhysical --physical)
  endif()
  add_test(NAME studio.bridge.device_inputs COMMAND Python3::Interpreter -B -X utf8
    "${CONTENT_ROOT}/tests/bridge/characters/device_inputs.py" --node "${STUDIO_CONTRACT_NODE}"
    --player "$<TARGET_FILE:studio>" --external "$<TARGET_FILE:studio_external_actor>"
    --out "${CMAKE_CURRENT_BINARY_DIR}/device-inputs" ${checkDevicePhysical})
  add_test(NAME studio.bridge.motion_inputs COMMAND Python3::Interpreter -B -X utf8
    "${CONTENT_ROOT}/tests/bridge/characters/motion.py" --node "${STUDIO_CONTRACT_NODE}"
    --player "$<TARGET_FILE:studio>" --out "${CMAKE_CURRENT_BINARY_DIR}/motion-inputs")
  add_test(NAME studio.bridge.player_crowd COMMAND Python3::Interpreter -B -X utf8
    "${CONTENT_ROOT}/tests/bridge/characters/crowd.py" --node "${STUDIO_CONTRACT_NODE}"
    --inspect "$<TARGET_FILE:studio_character_inputs>" --player "$<TARGET_FILE:studio>"
    --out "${CMAKE_CURRENT_BINARY_DIR}/crowd-fixture")
  set_tests_properties(studio.bridge.player_crowd studio.bridge.device_inputs studio.bridge.motion_inputs PROPERTIES TIMEOUT 220 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()

if(TARGET studio_host AND TARGET studio_surface_check AND TARGET studio_physics_check AND STUDIO_CONTRACT_NODE)
  add_test(NAME studio.bridge.player_characters COMMAND Python3::Interpreter -B -X utf8
    "${CONTENT_ROOT}/tests/bridge/characters/player.py" --node "${STUDIO_CONTRACT_NODE}"
    --player "$<TARGET_FILE:studio>" --host "$<TARGET_FILE:studio_host>"
    --surface "$<TARGET_FILE:studio_surface_check>" --manifest "${studio_xr_manifest}"
    --out "${CMAKE_CURRENT_BINARY_DIR}/player-fixture")
  set_tests_properties(studio.bridge.player_characters PROPERTIES TIMEOUT 280 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()

if(TARGET studio_host AND TARGET studio_physics_check AND STUDIO_CONTRACT_NODE)
  add_test(NAME studio.bridge.player_dynamics COMMAND Python3::Interpreter -B -X utf8
    "${CONTENT_ROOT}/tests/bridge/surface_player.py" --node "${STUDIO_CONTRACT_NODE}"
    --player "$<TARGET_FILE:studio>" --host "$<TARGET_FILE:studio_host>"
    --out "${CMAKE_CURRENT_BINARY_DIR}/surface-inputs")
  add_test(NAME studio.bridge.solver_reload COMMAND Python3::Interpreter -B -X utf8
    "${CONTENT_ROOT}/tests/bridge/surface_reload.py" --node "${STUDIO_CONTRACT_NODE}"
    --player "$<TARGET_FILE:studio>" --out "${CMAKE_CURRENT_BINARY_DIR}/surface-reload")
  set_tests_properties(studio.bridge.player_dynamics studio.bridge.solver_reload PROPERTIES TIMEOUT 210 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()

# Negative control for tests/gpu/queue_study. No runtime switch or second player in releases.
if(STUDIO_BUILD_PHYSICS_CHECKS)
  add_executable(studio_shared_check EXCLUDE_FROM_ALL src/main.cpp)
  target_link_libraries(studio_shared_check PRIVATE studio_player)
  target_compile_options(studio_shared_check PRIVATE "$<TARGET_PROPERTY:studio,COMPILE_OPTIONS>")
  target_compile_definitions(studio_shared_check PRIVATE STUDIO_TEST_SHARED_PRODUCER=1)
  set_target_properties(studio_shared_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_shared_check shaders content)
  add_test(NAME studio.physics.stall_evidence COMMAND Python3::Interpreter -B
    "${CONTENT_ROOT}/tests/gpu/queue_study/test_delivery.py")
endif()
