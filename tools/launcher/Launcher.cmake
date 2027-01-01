if(NOT WIN32)
  return()
endif()

# The build and the launcher consume the same generated contract inventory.
# This is a stale-build check, independent of engine release numbering.
block()
set(_manifest "${PROJECT_SOURCE_DIR}/contracts/generated/manifest.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_manifest}")
file(READ "${_manifest}" _text)
string(REPLACE "\r\n" "\n" _text "${_text}")
string(SHA256 _contract "${_text}")

add_executable(studio_host src/launcher/Host.cpp)
target_compile_definitions(studio_host PRIVATE STUDIO_LAUNCH_CONTRACT="${_contract}")
target_link_libraries(studio_host PRIVATE studio_player)
target_compile_options(studio_host PRIVATE "$<TARGET_PROPERTY:studio,COMPILE_OPTIONS>")
set_target_properties(studio_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_dependencies(studio_host shaders content)
# Both entry points consume the same application IR. A targeted player
# rebuild must replace a host stamped with the previous contract, too.
add_dependencies(studio studio_host)

if(STUDIO_CONTRACT_NODE AND TARGET studio_native_coordinates AND TARGET studio_native_observer)
  if(TARGET studio_live_consumers AND TARGET studio_native_runtime)
    add_test(NAME studio.launcher.core COMMAND "${CMAKE_COMMAND}" -E env
      "VK_ADD_LAYER_PATH=${SDK}/Bin"
      "${Python3_EXECUTABLE}" -X utf8 -B "${PROJECT_SOURCE_DIR}/tests/launcher/core.py"
      --native "$<TARGET_FILE:studio_live_consumers>" --runtime "$<TARGET_FILE:studio_native_runtime>"
      --observer "$<TARGET_FILE:studio_native_observer>" --provider "${STUDIO_PHYSICS_PROVIDER}"
      --program "${CMAKE_CURRENT_BINARY_DIR}/gpu-cases/camera-sustained.ir.json")
    set_tests_properties(studio.launcher.core PROPERTIES TIMEOUT 140)
  endif()
  if(TARGET studio_gpu_cases)
    add_test(NAME studio.launcher.windows COMMAND "${CMAKE_COMMAND}" -E env
      "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
      "${Python3_EXECUTABLE}" -X utf8 -B "${PROJECT_SOURCE_DIR}/tests/launcher/windows.py"
      --node "${STUDIO_CONTRACT_NODE}" --host "$<TARGET_FILE:studio_host>"
      --pair "${cameraChecks}/window-pair.ir.json")
    set_tests_properties(studio.launcher.windows PROPERTIES TIMEOUT 120)
  endif()
  add_test(NAME studio.launcher.program_limits COMMAND Python3::Interpreter -X utf8 -B
    "${PROJECT_SOURCE_DIR}/tests/launcher/program_limits.py" --node "${STUDIO_CONTRACT_NODE}"
    --bin "$<TARGET_FILE_DIR:studio_host>")
  set_tests_properties(studio.launcher.program_limits PROPERTIES TIMEOUT 210 ENVIRONMENT
    "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};STUDIO_AUTHORING_OFFLINE=1")
  add_test(NAME studio.launcher.signals COMMAND "${CMAKE_COMMAND}" -E env
    "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin" "VK_LAYER_VALIDATE_SYNC=1"
    "${Python3_EXECUTABLE}" -X utf8 -B "${PROJECT_SOURCE_DIR}/tests/launcher/signals.py"
    --node "${STUDIO_CONTRACT_NODE}" --host "$<TARGET_FILE:studio_host>")
  set_tests_properties(studio.launcher.signals PROPERTIES TIMEOUT 150)
  add_test(NAME studio.launcher.scene_signals COMMAND "${CMAKE_COMMAND}" -E env
    "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin" "VK_LAYER_VALIDATE_SYNC=1"
    "${Python3_EXECUTABLE}" -X utf8 -B "${PROJECT_SOURCE_DIR}/tests/launcher/scene_signals.py"
    --node "${STUDIO_CONTRACT_NODE}" --host "$<TARGET_FILE:studio_host>")
  set_tests_properties(studio.launcher.scene_signals PROPERTIES TIMEOUT 200)
  add_test(NAME studio.launcher.solver COMMAND "${CMAKE_COMMAND}" -E env
    "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
    "${Python3_EXECUTABLE}" -X utf8 -B "${PROJECT_SOURCE_DIR}/tests/launcher/solver.py"
    --node "${STUDIO_CONTRACT_NODE}" --host "$<TARGET_FILE:studio_host>"
    --ordinary "$<TARGET_FILE:studio_native_coordinates>" --mode "${STUDIO_PHYSICS_PROVIDER}")
  set_tests_properties(studio.launcher.solver PROPERTIES TIMEOUT 200)
  foreach(mode admission replay)
    add_test(NAME studio.launcher.${mode} COMMAND "${CMAKE_COMMAND}" -E env
      "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
      "${Python3_EXECUTABLE}" -X utf8 -B "${PROJECT_SOURCE_DIR}/tests/launcher/check.py"
      --node "${STUDIO_CONTRACT_NODE}" --mode "${mode}" --host "$<TARGET_FILE:studio_host>"
      --provider "${STUDIO_PHYSICS_PROVIDER}"
      --coordinates "$<TARGET_FILE:studio_native_coordinates>" --observer "$<TARGET_FILE:studio_native_observer>")
    set_tests_properties(studio.launcher.${mode} PROPERTIES TIMEOUT 180)
  endforeach()
  if((TARGET studio_physics_check OR STUDIO_PHYSICS_PROVIDER STREQUAL "NONE") AND
     CMAKE_BUILD_TYPE STREQUAL "Release" AND CMAKE_GENERATOR STREQUAL "Ninja")
    add_test(NAME studio.launcher.scene_package COMMAND Python3::Interpreter -X utf8 -B
      "${PROJECT_SOURCE_DIR}/tests/launcher/scene_package.py" --node "${STUDIO_CONTRACT_NODE}"
      --host "$<TARGET_FILE:studio_host>")
    set_tests_properties(studio.launcher.scene_package PROPERTIES TIMEOUT 180 ENVIRONMENT
      "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};STUDIO_AUTHORING_OFFLINE=1;VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1")
    add_library(studio_admission_probe MODULE tests/launcher/Admission.c)
    target_compile_features(studio_admission_probe PRIVATE c_std_17)
    target_include_directories(studio_admission_probe PRIVATE "${src}")
    set_target_properties(studio_admission_probe PROPERTIES
      LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/native"
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/native")
    add_dependencies(studio_native_host studio_admission_probe)
    add_test(NAME studio.launcher.command_package COMMAND Python3::Interpreter -X utf8 -B
      "${PROJECT_SOURCE_DIR}/tests/launcher/command_package.py" --node "${STUDIO_CONTRACT_NODE}"
      --host "$<TARGET_FILE:studio_host>" --probe "$<TARGET_FILE:studio_admission_probe>"
      --driver "$<TARGET_FILE:studio_native_host>")
    set_tests_properties(studio.launcher.command_package PROPERTIES TIMEOUT 180 ENVIRONMENT
      "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};STUDIO_AUTHORING_OFFLINE=1;VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1")
    add_test(NAME studio.launcher.graph_package COMMAND Python3::Interpreter -X utf8 -B
      "${PROJECT_SOURCE_DIR}/tests/launcher/graph_package.py" --node "${STUDIO_CONTRACT_NODE}"
      --bin "$<TARGET_FILE_DIR:studio_host>")
    set_tests_properties(studio.launcher.graph_package PROPERTIES TIMEOUT 240 ENVIRONMENT
      "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};STUDIO_AUTHORING_OFFLINE=1;VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1")
    if(TARGET studio_pass_single)
      add_test(NAME studio.launcher.pass_package COMMAND Python3::Interpreter -X utf8 -B
        "${PROJECT_SOURCE_DIR}/tests/launcher/pass_package.py" --node "${STUDIO_CONTRACT_NODE}"
        --bin "$<TARGET_FILE_DIR:studio_host>" --pass-dll "$<TARGET_FILE:studio_pass_single>"
        --queue-dll "$<TARGET_FILE:studio_submit_d3d12>" --opaque-dll "$<TARGET_FILE:studio_submit_opaque>")
      set_tests_properties(studio.launcher.pass_package PROPERTIES TIMEOUT 300 ENVIRONMENT
        "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};STUDIO_AUTHORING_OFFLINE=1;VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1")
    endif()
    if(TEST studio.renderer.tables)
      set_tests_properties(studio.renderer.tables PROPERTIES FIXTURES_SETUP baked_tables)
      add_test(NAME studio.launcher.table_package COMMAND Python3::Interpreter -X utf8 -B
        "${PROJECT_SOURCE_DIR}/tests/launcher/table_package.py" --node "${STUDIO_CONTRACT_NODE}"
        --bin "$<TARGET_FILE_DIR:studio_host>" --fixture "${CMAKE_CURRENT_BINARY_DIR}/table-plans")
      set_tests_properties(studio.launcher.table_package PROPERTIES TIMEOUT 180 FIXTURES_REQUIRED baked_tables
        ENVIRONMENT "FRAME_WORK=${STUDIO_WORK};VULKAN_SDK=${SDK};STUDIO_AUTHORING_OFFLINE=1;VK_ADD_LAYER_PATH=${SDK}/Bin;VK_LAYER_VALIDATE_SYNC=1")
    endif()
  endif()
endif()
endblock()
