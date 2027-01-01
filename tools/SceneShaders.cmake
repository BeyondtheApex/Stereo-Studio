# A scene may load draw templates on a renderer-only host without a runtime.
add_library(studio_scene_shaders STATIC src/bridge/SceneShaders.cpp)
target_link_libraries(studio_scene_shaders PUBLIC studio_renderer PRIVATE studio_json)
add_executable(studio_scene_templates tests/bridge/Templates.cpp)
target_link_libraries(studio_scene_templates PRIVATE studio_scene_shaders)
set_target_properties(studio_scene_templates PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.bridge.scene_transition COMMAND Python3::Interpreter -B
  "${PROJECT_SOURCE_DIR}/tests/performance/test_scene_transition.py")
if(STUDIO_CONTRACT_NODE)
  add_test(NAME studio.bridge.templates COMMAND Python3::Interpreter -B
    "${PROJECT_SOURCE_DIR}/tests/bridge/templates.py" "${STUDIO_CONTRACT_NODE}"
    "$<TARGET_FILE:studio_scene_templates>" "${CMAKE_CURRENT_BINARY_DIR}/template-plans")
  add_test(NAME studio.bridge.ports COMMAND Python3::Interpreter -B
    "${PROJECT_SOURCE_DIR}/tests/bridge/ports.py" "${STUDIO_CONTRACT_NODE}"
    "$<TARGET_FILE:studio_scene_templates>" "${CMAKE_CURRENT_BINARY_DIR}/template-plans")
  set_tests_properties(studio.bridge.templates studio.bridge.ports PROPERTIES TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
