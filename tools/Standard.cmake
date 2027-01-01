# Only this test links the optional standard shader library to sample programs.
# Its graph executes using the same public renderer as arbitrary user programs.
add_executable(studio_standard_check tests/gpu/standard/Execute.cpp)
add_executable(studio_standard_visibility tests/gpu/standard/Visibility.cpp)
add_executable(studio_standard_measure tests/gpu/standard/Measure.cpp)
add_executable(studio_standard_tables tests/gpu/standard/Tables.cpp)
add_executable(studio_standard_pool tests/gpu/standard/Pool.cpp)
target_link_libraries(studio_standard_pool PRIVATE studio_renderer)
target_link_libraries(studio_standard_check PRIVATE studio_renderer)
target_link_libraries(studio_standard_visibility PRIVATE studio_renderer)
target_link_libraries(studio_standard_measure PRIVATE studio_renderer)
target_link_libraries(studio_standard_tables PRIVATE studio_renderer)
set_target_properties(studio_standard_check studio_standard_visibility studio_standard_measure
  studio_standard_tables studio_standard_pool PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
if(STUDIO_CONTRACT_NODE)
  add_executable(studio_standard_mask tests/gpu/standard/mask/Mask.cpp)
  target_link_libraries(studio_standard_mask PRIVATE studio_renderer)
  set_target_properties(studio_standard_mask PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  set(standardCases "${PROJECT_SOURCE_DIR}/tests/gpu/standard")
  set(standardPrograms "${CMAKE_CURRENT_BINARY_DIR}/standard-plans")
  add_test(NAME studio.renderer.standard COMMAND Python3::Interpreter -B "${standardCases}/standard.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_plan>" "$<TARGET_FILE:studio_standard_check>" "${standardPrograms}")
  add_test(NAME studio.renderer.visibility COMMAND Python3::Interpreter -B "${standardCases}/visibility.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_plan>" "$<TARGET_FILE:studio_standard_visibility>"
    "${CMAKE_CURRENT_BINARY_DIR}/visibility-plans")
  add_test(NAME studio.renderer.tables COMMAND Python3::Interpreter -B "${standardCases}/tables.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_plan>" "$<TARGET_FILE:studio_standard_tables>"
    "${CMAKE_CURRENT_BINARY_DIR}/table-plans")
  add_test(NAME studio.renderer.pool COMMAND Python3::Interpreter -B "${standardCases}/pool.py"
    --node "${STUDIO_CONTRACT_NODE}" --admit "$<TARGET_FILE:studio_render_plan>" --exe "$<TARGET_FILE:studio_standard_pool>"
    --out "${CMAKE_CURRENT_BINARY_DIR}/pool-plans")
  add_test(NAME studio.renderer.mask COMMAND Python3::Interpreter -B "${standardCases}/mask/run.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_standard_mask>" "${CMAKE_CURRENT_BINARY_DIR}/masked")
  set_tests_properties(studio.renderer.mask studio.renderer.standard studio.renderer.visibility studio.renderer.tables studio.renderer.pool PROPERTIES TIMEOUT 240 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
