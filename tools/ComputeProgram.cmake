if(STUDIO_NATIVE_FEM_CONTACTS)
  studio_kernel_test(studio_physics_dispatch studio.physics.dispatch Physics studio_runtime physicalArgs physicalRead)
  add_dependencies(studio_physics_dispatch content)
  set_tests_properties(studio.physics.dispatch PROPERTIES ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
  add_test(NAME studio.physics.cadence COMMAND Python3::Interpreter -B
    "${PROJECT_SOURCE_DIR}/tests/physics/check_cadence.py" "$<TARGET_FILE:studio_physics_dispatch>")
  set_tests_properties(studio.physics.cadence PROPERTIES TIMEOUT 180)
endif()

if(STUDIO_CONTRACT_NODE)
  # Consume the same TS-authored geometry kernel used by the raster geometry test.
  set(queryIr "${CMAKE_CURRENT_BINARY_DIR}/ray-fixture/geometry.ir.json")
  add_custom_command(OUTPUT "${queryIr}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/ray-fixture"
    COMMAND "${CMAKE_COMMAND}" -E env "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}"
      "${STUDIO_CONTRACT_NODE}" "${src}/../authoring/build.mjs" "${src}/../tests/compute/geometry.ts" --out "${queryIr}"
    DEPENDS "${src}/../tests/compute/geometry.ts" "${src}/../authoring/build.mjs"
      "${src}/../authoring/diagnostics.mjs" "${src}/../authoring/locations.ts" "${src}/../authoring/domain.mjs"
      "${src}/../authoring/shaders.mjs" "${src}/../authoring/studio.ts" "${src}/../authoring/sdk.ts" ${studioSceneSources}
      "${src}/../authoring/compute.mjs" "${src}/../authoring/compute.ts"
      "${src}/../authoring/compute-reflection.mjs" ${studioRendererCompiler}
      "${src}/../authoring/kernels/programs.ts" "${src}/../authoring/kernels/elementGuard.slangh"
      "${src}/../authoring/kernels/geometry.slangh" "${src}/../tests/compute/kernels/programs.ts"
      "${src}/../tests/compute/kernels/geometryCommand.slang" "${src}/../tests/compute/kernels/geometryForm.slang"
      "${src}/../authoring/generated/wire.ts" "${src}/../authoring/generated/checks.cjs"
    VERBATIM)
  add_executable(studio_ray_query "${src}/../tests/gpu/compute/Query.cpp" "${queryIr}")
  studio_compute_module(studio_ray_query "${src}/../tests/gpu/compute/Query.slang" probeRay test_compute_probeRay -capability spvRayQueryKHR)
  target_include_directories(studio_ray_query PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(studio_ray_query PRIVATE studio_runtime)
  set_target_properties(studio_ray_query PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_ray_query content)
  add_test(NAME studio.gpu.query COMMAND studio_ray_query "${queryIr}")
  set_tests_properties(studio.gpu.query PROPERTIES TIMEOUT 90 SKIP_RETURN_CODE 77 ENVIRONMENT
    "VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
