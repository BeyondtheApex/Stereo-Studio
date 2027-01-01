# A host may link these adapters. Neither domain links the bridge.
add_library(studio_scene_bridge STATIC src/bridge/Records.cpp src/bridge/Events.cpp)
target_link_libraries(studio_scene_bridge PUBLIC studio_runtime_core studio_renderer studio_scene_shaders)
add_executable(studio_bridge_checks tests/bridge/Records.cpp)
add_executable(studio_bridge_flow tests/bridge/flow/Flow.cpp)
target_link_libraries(studio_bridge_flow PRIVATE studio_scene_bridge)
set_target_properties(studio_bridge_flow PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
target_link_libraries(studio_bridge_checks PRIVATE studio_scene_bridge)
set_target_properties(studio_bridge_checks PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
if(STUDIO_CONTRACT_NODE)
  add_test(NAME studio.bridge.sources COMMAND Python3::Interpreter -B
    "${PROJECT_SOURCE_DIR}/tests/bridge/sources.py" "${STUDIO_CONTRACT_NODE}"
    "$<TARGET_FILE:studio_bridge_checks>" "${CMAKE_CURRENT_BINARY_DIR}/bridge-plans")
  set_tests_properties(studio.bridge.sources PROPERTIES TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
  add_test(NAME studio.bridge.flow COMMAND Python3::Interpreter -B
    "${PROJECT_SOURCE_DIR}/tests/bridge/flow/run.py" --node "${STUDIO_CONTRACT_NODE}"
    --exe "$<TARGET_FILE:studio_bridge_flow>" --admit "$<TARGET_FILE:studio_render_plan>"
    --out "${CMAKE_CURRENT_BINARY_DIR}/flow-plans")
  set_tests_properties(studio.bridge.flow PROPERTIES TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK}")
endif()

add_executable(studio_event_bridge tests/bridge/Events.cpp)
target_link_libraries(studio_event_bridge PRIVATE studio_scene_bridge studio_control)
set_target_properties(studio_event_bridge PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_dependencies(studio_event_bridge studio_event_source)
if(STUDIO_CONTRACT_NODE)
  add_test(NAME studio.bridge.events COMMAND Python3::Interpreter -B
    "${PROJECT_SOURCE_DIR}/tests/bridge/events.py" "${STUDIO_CONTRACT_NODE}"
    "$<TARGET_FILE:studio_event_bridge>" "$<TARGET_FILE:studio_event_source>" "${CMAKE_CURRENT_BINARY_DIR}/event-plans")
  set_tests_properties(studio.bridge.events PROPERTIES TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()

# The optional source imports the solver port in the application layer.
# A renderer, runtime or record-only build has no dependency on this target.
add_library(studio_solver_bridge STATIC src/bridge/Solver.cpp)
target_link_libraries(studio_solver_bridge PUBLIC studio_scene_bridge studio_physics)
if(TARGET studio_physics_check AND STUDIO_CONTRACT_NODE)
  add_executable(studio_solver_bridge_checks tests/bridge/Solver.cpp)
  target_link_libraries(studio_solver_bridge_checks PRIVATE studio_solver_bridge)
  target_compile_definitions(studio_solver_bridge_checks PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN STUDIO_SOLVER_${STUDIO_PHYSICS_PROVIDER})
  add_dependencies(studio_solver_bridge_checks studio_physics_check)
  set_target_properties(studio_solver_bridge_checks PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/src/physics")
  add_test(NAME studio.bridge.solver COMMAND Python3::Interpreter -B
    "${PROJECT_SOURCE_DIR}/tests/bridge/solver.py" "${STUDIO_CONTRACT_NODE}"
    "$<TARGET_FILE:studio_solver_bridge_checks>" "${CMAKE_CURRENT_BINARY_DIR}/solver-plans")
  add_executable(studio_live_bridge tests/bridge/Live.cpp src/runtime/HostInterval.cpp)
  target_link_libraries(studio_live_bridge PRIVATE studio_solver_bridge studio_control studio_json)
  add_dependencies(studio_live_bridge studio_physics_check studio_event_source)
  set_target_properties(studio_live_bridge PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/src/physics")
  add_test(NAME studio.bridge.live COMMAND Python3::Interpreter -B
    "${PROJECT_SOURCE_DIR}/tests/bridge/live.py" --node "${STUDIO_CONTRACT_NODE}"
    --exe "$<TARGET_FILE:studio_live_bridge>" --module "$<TARGET_FILE:studio_event_source>"
    --out "${CMAKE_CURRENT_BINARY_DIR}/live-plans")
  set_tests_properties(studio.bridge.solver studio.bridge.live PROPERTIES TIMEOUT 210 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
