# Optional adapter. It shares the importer, decoder and native skin streams
# with the player, but links neither a window, a physics plugin nor the player.
add_library(studio_character_bridge STATIC src/bridge/scene/CharacterSource.cpp)
target_link_libraries(studio_character_bridge PUBLIC studio_character studio_renderer
  PRIVATE studio_image_codecs studio_json studio_assets)
target_include_directories(studio_character_bridge PRIVATE "${DEPS}/stb")
target_compile_definitions(studio_character_bridge PRIVATE _CRT_SECURE_NO_WARNINGS)
add_executable(studio_character_inputs src/bridge/CharacterInputs.cpp)
target_link_libraries(studio_character_inputs PRIVATE studio_character_bridge)
set_target_properties(studio_character_inputs PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
if(TARGET studio_physics_check AND STUDIO_CONTRACT_NODE)
  add_executable(studio_character_scene tests/bridge/characters/Execute.cpp)
  add_executable(studio_character_measure EXCLUDE_FROM_ALL tests/bridge/characters/Measure.cpp)
  foreach(consumer studio_character_scene studio_character_measure)
    target_link_libraries(${consumer} PRIVATE studio_character_bridge studio_solver_bridge)
    add_dependencies(${consumer} studio_physics_check studio_character_inputs)
    set_target_properties(${consumer} PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/src/physics")
  endforeach()
  add_test(NAME studio.bridge.characters COMMAND Python3::Interpreter -B
    "${PROJECT_SOURCE_DIR}/tests/bridge/characters/run.py" --node "${STUDIO_CONTRACT_NODE}"
    --inspect "$<TARGET_FILE:studio_character_inputs>" --exe "$<TARGET_FILE:studio_character_scene>"
    --out "${CMAKE_CURRENT_BINARY_DIR}/character-plans")
  set_tests_properties(studio.bridge.characters PROPERTIES TIMEOUT 240 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
