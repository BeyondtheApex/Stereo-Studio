set(geometryStudy "${src}/../tests/gpu/geometry")
add_executable(studio_geometry_study "${geometryStudy}/Draw.cpp")
target_include_directories(studio_geometry_study PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(studio_geometry_study PRIVATE studio_renderer)
set_target_properties(studio_geometry_study PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
foreach(entry IN ITEMS gridVertex gridMesh)
  studio_compute_module(studio_geometry_study "${geometryStudy}/Cells.slang" "${entry}" "${entry}" -capability sm_6_6)
endforeach()
foreach(entry IN ITEMS gridFixed gridIndexed gridLayer)
  studio_compute_module(studio_geometry_study "${geometryStudy}/Shade.slang" "${entry}" "${entry}" -capability sm_6_6)
endforeach()
add_test(NAME studio.gpu.geometry COMMAND Python3::Interpreter -B "${geometryStudy}/run.py"
  --exe "$<TARGET_FILE:studio_geometry_study>" --out "${CMAKE_CURRENT_BINARY_DIR}/geometry-study")
set_tests_properties(studio.gpu.geometry PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120
  ENVIRONMENT "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK}")

if(STUDIO_CONTRACT_NODE)
  add_executable(studio_mesh_renderer "${geometryStudy}/mesh/Tiles.cpp")
  target_link_libraries(studio_mesh_renderer PRIVATE studio_renderer)
  set_target_properties(studio_mesh_renderer PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.renderer.mesh COMMAND Python3::Interpreter -B "${geometryStudy}/mesh/run.py"
    "${STUDIO_CONTRACT_NODE}" "$<TARGET_FILE:studio_mesh_renderer>" "${CMAKE_CURRENT_BINARY_DIR}/mesh")
  set_tests_properties(studio.renderer.mesh PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
