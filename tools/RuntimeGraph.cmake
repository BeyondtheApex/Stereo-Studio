if(WIN32)
  add_executable(studio_gpu_ownership "${src}/../tests/gpu/Ownership.cpp")
  target_link_libraries(studio_gpu_ownership PRIVATE studio_runtime)
  set_target_properties(studio_gpu_ownership PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.gpu.ownership COMMAND studio_gpu_ownership)
  set_tests_properties(studio.gpu.ownership PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
  add_executable(studio_gpu_exchange "${src}/../tests/gpu/ProcessExchange.cpp")
  target_link_libraries(studio_gpu_exchange PRIVATE studio_runtime)
  target_include_directories(studio_gpu_exchange PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  add_dependencies(studio_gpu_exchange studio_compute_check)
  set_target_properties(studio_gpu_exchange PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.gpu.exchange COMMAND Python3::Interpreter -B
    "${src}/../tests/gpu/process_exchange.py" "$<TARGET_FILE:studio_gpu_exchange>")
  set_tests_properties(studio.gpu.exchange PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77 ENVIRONMENT
    "VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
endif()
add_executable(studio_gpu_costs EXCLUDE_FROM_ALL "${src}/../tests/gpu/PoolCosts.cpp")
target_link_libraries(studio_gpu_costs PRIVATE studio_runtime)
set_target_properties(studio_gpu_costs PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_executable(studio_gpu_resources "${src}/../tests/gpu/Resources.cpp")
target_link_libraries(studio_gpu_resources PRIVATE studio_runtime)
set_target_properties(studio_gpu_resources PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.gpu.resources COMMAND studio_gpu_resources)
set_tests_properties(studio.gpu.resources PROPERTIES TIMEOUT 60 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
add_executable(studio_gpu_peer "${src}/../tests/gpu/Peer.cpp")
target_link_libraries(studio_gpu_peer PRIVATE studio_runtime)
target_include_directories(studio_gpu_peer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
add_dependencies(studio_gpu_peer studio_compute_check)
set_target_properties(studio_gpu_peer PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.gpu.peer COMMAND studio_gpu_peer)
set_tests_properties(studio.gpu.peer PROPERTIES TIMEOUT 75 ENVIRONMENT
  "VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
add_test(NAME studio.gpu.submission_checks COMMAND Python3::Interpreter -B
  "${src}/../tests/gpu/test_submission_audit.py")
set(solverTestMode)
if(STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
  set(solverTestMode --without-solver)
endif()
add_test(NAME studio.gpu.submission_sites COMMAND Python3::Interpreter -B
  "${src}/../tests/gpu/submission_sites.py" --deps "${DEPS}" --registry "${SDK}/share/vulkan/registry/vk.xml" ${solverTestMode})
if(STUDIO_CONTRACT_NODE AND EXISTS "${src}/main.cpp")
  add_test(NAME studio.gpu.timeline.trace COMMAND Python3::Interpreter -B
    "${src}/../tests/gpu/check_timeline.py" --player "$<TARGET_FILE:studio>" --node "${STUDIO_CONTRACT_NODE}" ${solverTestMode})
  set_tests_properties(studio.gpu.timeline.trace PROPERTIES TIMEOUT 210
    ENVIRONMENT "VK_ADD_LAYER_PATH=${SDK}/Bin;FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK}")
endif()
add_executable(studio_gpu_growth "${src}/../tests/gpu/Growth.cpp")
target_link_libraries(studio_gpu_growth PRIVATE studio_runtime)
target_include_directories(studio_gpu_growth PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
add_dependencies(studio_gpu_growth studio_compute_check)
set_target_properties(studio_gpu_growth PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.gpu.growth COMMAND studio_gpu_growth)
set_tests_properties(studio.gpu.growth PROPERTIES TIMEOUT 90 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
# The CLI fallback is built by the same TS/Slang authoring path as any
# user preset. A native-only packager can supply the generated include.
set(STUDIO_SAMPLING_INCLUDE "" CACHE FILEPATH "Offline authoring/build.mjs --embed-sampling output")
set(sampling "${CMAKE_CURRENT_BINARY_DIR}/sampling.inc")
if(STUDIO_SAMPLING_INCLUDE)
  configure_file("${STUDIO_SAMPLING_INCLUDE}" "${sampling}" COPYONLY)
elseif(STUDIO_CONTRACT_NODE)
  set(author "${PROJECT_SOURCE_DIR}/authoring")
  add_custom_command(OUTPUT "${sampling}"
    COMMAND "${CMAKE_COMMAND}" -E env "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}"
      "${STUDIO_CONTRACT_NODE}" "${author}/build.mjs" --embed-sampling "${sampling}"
    DEPENDS "${author}/build.mjs" "${author}/compute.mjs" "${author}/compute.ts"
            "${author}/diagnostics.mjs" "${author}/locations.ts" "${author}/domain.mjs"
            "${author}/compute-reflection.mjs" ${studioRendererCompiler}
            "${author}/sampling.ts" "${author}/sdk.ts" ${studioSceneSources} "${author}/kernels/sampling.slang"
            "${author}/kernels/programs.ts" "${author}/kernels/interpolate.slang"
            "${author}/generated/sources.ts" "${author}/generated/wire.ts"
            "${author}/generated/checks.cjs" "${author}/package-lock.json"
            "${src}/../shaders/poseLayout.slangh"
    VERBATIM)
else()
  message(STATUS "Building without the legacy CLI sampling preset (supply STUDIO_SAMPLING_INCLUDE to embed it)")
endif()
if(STUDIO_CONTRACT_NODE OR STUDIO_SAMPLING_INCLUDE)
  target_sources(studio_compute_program PRIVATE "${sampling}")
  set_source_files_properties("${src}/bridge/compute/Asset.cpp" PROPERTIES COMPILE_DEFINITIONS STUDIO_SAMPLING_PRESET)
endif()
target_include_directories(studio_runtime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
if(STUDIO_NATIVE_FEM_CONTACTS)
  add_executable(studio_gpu_interpolation "${src}/../tests/physics/interpolation.cpp")
  target_link_libraries(studio_gpu_interpolation PRIVATE studio_runtime)
  set_target_properties(studio_gpu_interpolation PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.physics.interpolation COMMAND studio_gpu_interpolation)
  set_tests_properties(studio.physics.interpolation PROPERTIES TIMEOUT 90)
endif()
if(EXISTS "${src}/main.cpp")
  add_executable(studio_gpu_prepare "${src}/../tests/gpu/Prepared.cpp")
  target_link_libraries(studio_gpu_prepare PRIVATE studio_runtime)
  set_target_properties(studio_gpu_prepare PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_gpu_prepare shaders content)
  add_test(NAME studio.gpu.preparation COMMAND studio_gpu_prepare "${AppBin}")
  set_tests_properties(studio.gpu.preparation PROPERTIES TIMEOUT 90)
endif()
