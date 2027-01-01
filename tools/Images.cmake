set(imageTests "${PROJECT_SOURCE_DIR}/tests/gpu/images")
add_executable(studio_image_formats "${imageTests}/Formats.cpp")
target_link_libraries(studio_image_formats PRIVATE studio_renderer)
set_target_properties(studio_image_formats PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_executable(studio_textures "${imageTests}/Textures.cpp")
target_link_libraries(studio_textures PRIVATE studio_renderer)
set_target_properties(studio_textures PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_executable(studio_residency "${imageTests}/Residence.cpp")
target_link_libraries(studio_residency PRIVATE studio_renderer)
set_target_properties(studio_residency PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_executable(studio_bindless "${imageTests}/Bindless.cpp")
target_link_libraries(studio_bindless PRIVATE studio_renderer)
set_target_properties(studio_bindless PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_executable(studio_shared_tables "${imageTests}/SharedTables.cpp")
target_link_libraries(studio_shared_tables PRIVATE studio_renderer)
set_target_properties(studio_shared_tables PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
if(STUDIO_CONTRACT_NODE)
  set(imageApplication)
  if(STUDIO_BUILD_ALL AND NOT STUDIO_RENDERER_ONLY AND EXISTS "${src}/main.cpp")
    set(imageApplication "$<TARGET_FILE:studio>")
  endif()
  add_test(NAME studio.renderer.formats COMMAND Python3::Interpreter -B "${imageTests}/formats.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_plan>" "$<TARGET_FILE:studio_image_formats>"
    "${CMAKE_CURRENT_BINARY_DIR}/image-plans" ${imageApplication})
  add_test(NAME studio.renderer.textures COMMAND Python3::Interpreter -B "${imageTests}/textures.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_plan>" "$<TARGET_FILE:studio_textures>"
    "${CMAKE_CURRENT_BINARY_DIR}/texture-plans" ${imageApplication})
  add_test(NAME studio.renderer.residency COMMAND Python3::Interpreter -B "${imageTests}/residency.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_plan>" "$<TARGET_FILE:studio_residency>"
    "${CMAKE_CURRENT_BINARY_DIR}/residency-plans" ${imageApplication})
  add_test(NAME studio.renderer.bindless COMMAND Python3::Interpreter -B "${imageTests}/bindless.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_plan>" "$<TARGET_FILE:studio_bindless>"
    "${CMAKE_CURRENT_BINARY_DIR}/bindless-plans" ${imageApplication})
  add_test(NAME studio.renderer.shared_tables COMMAND Python3::Interpreter -B "${imageTests}/shared_tables.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_render_plan>" "$<TARGET_FILE:studio_shared_tables>"
    "${CMAKE_CURRENT_BINARY_DIR}/shared-table-plans")
  set_tests_properties(studio.renderer.shared_tables PROPERTIES SKIP_RETURN_CODE 77)
  set_tests_properties(studio.renderer.formats studio.renderer.textures studio.renderer.residency
    studio.renderer.bindless studio.renderer.shared_tables PROPERTIES TIMEOUT 180 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
