function(studio_compute_module target input entry stem)
  set(kernel "${CMAKE_CURRENT_BINARY_DIR}/${stem}")
  add_custom_command(OUTPUT "${kernel}.inc"
    COMMAND "${SLANGC}" "${input}" -entry "${entry}"
      -profile spirv_1_5 -target spirv ${ARGN} -fvk-use-entrypoint-name -o "${kernel}.spv"
    COMMAND "${VAL}" --target-env vulkan1.4 "${kernel}.spv"
    COMMAND "${CMAKE_COMMAND}" "-DFILE_BASE=${kernel}" -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/EmbedSpirv.cmake"
    DEPENDS "${input}" "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/EmbedSpirv.cmake"
    VERBATIM)
  target_sources(${target} PRIVATE "${kernel}.inc")
endfunction()

target_sources(studio_renderer PRIVATE "${src}/gpu/compute/Pipeline.cpp" "${src}/gpu/compute/Draw.cpp")
target_include_directories(studio_renderer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
studio_compute_module(studio_renderer "${src}/gpu/compute/Validate.slang" validateIndirect validateIndirect)
foreach(entry IN ITEMS validateDraw validateDrawCounted validateCount validateIndices)
  studio_compute_module(studio_renderer "${src}/gpu/compute/Draw.slang" "${entry}" "${entry}")
endforeach()

function(studio_kernel_test target testName input library)
  set(computeTest "${src}/../tests/gpu/compute")
  add_executable(${target} "${computeTest}/${input}.cpp")
  foreach(entry IN LISTS ARGN)
    studio_compute_module(${target} "${computeTest}/${input}.slang" "${entry}" "test_compute_${entry}")
  endforeach()
  target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(${target} PRIVATE ${library})
  set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME ${testName} COMMAND ${target})
  set_tests_properties(${testName} PROPERTIES TIMEOUT 90)
endfunction()

function(studio_graphics_fixture target input stem prefix)
  foreach(stage IN LISTS ARGN)
    set(output "${CMAKE_CURRENT_BINARY_DIR}/${stem}.${stage}.spv")
    add_custom_command(OUTPUT "${output}"
      COMMAND "${SLANGC}" "${input}" -entry "${prefix}${stage}"
        -profile spirv_1_5 -target spirv -o "${output}"
      COMMAND "${VAL}" --target-env vulkan1.4 "${output}"
      DEPENDS "${input}" VERBATIM)
    target_sources(${target} PRIVATE "${output}")
  endforeach()
endfunction()

studio_kernel_test(studio_compute_check studio.gpu.compute Dispatch studio_renderer produce consume grid streams)
studio_kernel_test(studio_ray_versions studio.gpu.rays.versions Hierarchy studio_renderer)
studio_compute_module(studio_ray_versions "${src}/../tests/gpu/compute/Hierarchy.slang" inspectHierarchy
  test_compute_inspectHierarchy -capability spvRayQueryKHR)
add_test(NAME studio.gpu.rays.peer COMMAND studio_ray_versions --peer)
add_test(NAME studio.gpu.rays.dedicated COMMAND studio_ray_versions --dedicated)
set_tests_properties(studio.gpu.rays.versions studio.gpu.rays.peer studio.gpu.rays.dedicated
  PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90 ENVIRONMENT
  "VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
studio_kernel_test(studio_slot_reuse studio.gpu.reuse Reuse studio_renderer)
add_dependencies(studio_slot_reuse studio_compute_check)
studio_kernel_test(studio_external_buffer studio.gpu.external External studio_renderer)
add_dependencies(studio_external_buffer studio_compute_check)
set_tests_properties(studio.gpu.compute studio.gpu.reuse studio.gpu.external PROPERTIES ENVIRONMENT
  "VK_LAYER_VALIDATE_SYNC=1;VK_LAYER_SYNCVAL_SHADER_ACCESSES_HEURISTIC=1")
studio_kernel_test(studio_compute_guard studio.gpu.compute.guard Guard studio_renderer produceUnchecked markGroups)
studio_kernel_test(studio_draw_guard studio.gpu.draw.guard Draw studio_renderer generateDraw)
studio_kernel_test(studio_multidraw_check studio.gpu.draw.batch MultiDraw studio_renderer generateBatch)
set_tests_properties(studio.gpu.draw.batch PROPERTIES ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
studio_graphics_fixture(studio_multidraw_check "${src}/../tests/gpu/compute/MultiDraw.slang" batch batch Vertex Fragment)
studio_kernel_test(studio_storage_images studio.gpu.compute.images StorageImages studio_renderer accumulate)
studio_compute_module(studio_storage_images "${src}/../tests/gpu/compute/ReadImage.slang" extract test_compute_extract)
set_tests_properties(studio.gpu.compute.images PROPERTIES ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
studio_graphics_fixture(studio_draw_guard "${src}/../tests/xr/eyes.slang" draw "" vert frag)

include(tools/Visibility.cmake)
