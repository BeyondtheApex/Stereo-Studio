if(WIN32 AND STUDIO_CONTRACT_NODE)
  # The test libraries all build independently. None links engine objects, EnTT, GLM, SDL or PhysX.
  add_library(studio_native_coordinates MODULE tests/native/Calibrate.c)
  add_library(studio_native_observer MODULE tests/native/Observe.cpp)
  add_library(studio_native_device MODULE tests/native/Device.cpp)
  add_library(studio_native_bias MODULE tests/native/Aggregate.cpp)
  target_compile_features(studio_native_bias PRIVATE cxx_std_23)
  target_compile_definitions(studio_native_bias PRIVATE STUDIO_TEST_TOTALS_NAME="meters.bias")
  add_library(studio_tracker_host MODULE tests/native/JointSource.cpp)
  add_library(studio_tracker_shared MODULE tests/native/JointSource.cpp)
  target_compile_features(studio_tracker_host PRIVATE cxx_std_23)
  target_compile_features(studio_tracker_shared PRIVATE cxx_std_23)
  target_compile_definitions(studio_tracker_shared PRIVATE JOINT_SHARED)
  add_executable(studio_retarget tests/native/Retarget.cpp)
  target_link_libraries(studio_retarget PRIVATE studio_runtime)
  set_target_properties(studio_retarget PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_retarget shaders content studio_tracker_host studio_tracker_shared studio_host studio)
  function(studio_retarget_case check provider)
    add_test(NAME studio.native.retarget.${check} COMMAND "${CMAKE_COMMAND}" -E env
      "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin" "VK_LAYER_VALIDATE_SYNC=1"
      "${Python3_EXECUTABLE}" -X utf8 -B "${PROJECT_SOURCE_DIR}/tests/native/retarget.py"
      --host "$<TARGET_FILE:studio_host>" --node "${STUDIO_CONTRACT_NODE}" --case ${check}
      --check "$<TARGET_FILE:studio_retarget>" --module "$<TARGET_FILE:${provider}>"
      --host-module "$<TARGET_FILE:studio_tracker_host>")
    set_tests_properties(studio.native.retarget.${check} PROPERTIES TIMEOUT 180)
    if(provider STREQUAL "studio_tracker_shared")
      set_tests_properties(studio.native.retarget.${check} PROPERTIES SKIP_RETURN_CODE 77)
    endif()
  endfunction()
  studio_retarget_case(host studio_tracker_host)
  studio_retarget_case(shared studio_tracker_shared)
  if(NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
    studio_retarget_case(world studio_tracker_shared)
  endif()
  target_compile_features(studio_native_device PRIVATE cxx_std_23)
  foreach(target studio_native_coordinates studio_native_observer studio_native_device
                 studio_native_bias studio_tracker_host studio_tracker_shared)
    target_include_directories(${target} PRIVATE "${src}")
    set_target_properties(${target} PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/native"
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/native")
  endforeach()
  target_compile_features(studio_native_coordinates PRIVATE c_std_17)
  target_compile_features(studio_native_observer PRIVATE cxx_std_23)
  add_executable(studio_native_runtime tests/native/Runtime.cpp)
  target_link_libraries(studio_native_runtime PRIVATE studio_runtime EnTT::EnTT)
  set_target_properties(studio_native_runtime PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_native_runtime content studio_native_observer)
  add_executable(studio_system_delivery tests/native/Delivery.cpp)
  target_link_libraries(studio_system_delivery PRIVATE studio_runtime EnTT::EnTT)
  set_target_properties(studio_system_delivery PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_system_delivery studio_native_relay studio_native_aggregate)
  add_test(NAME studio.native.delivery COMMAND studio_system_delivery
    "$<TARGET_FILE:studio_native_relay>" "$<TARGET_FILE:studio_native_aggregate>")
  set_tests_properties(studio.native.delivery PROPERTIES TIMEOUT 20)
  add_executable(studio_native_events tests/native/Events.cpp)
  target_link_libraries(studio_native_events PRIVATE studio_runtime EnTT::EnTT)
  set_target_properties(studio_native_events PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_native_events studio_event_source studio_native_relay studio_native_aggregate)
  add_test(NAME studio.native.events COMMAND studio_native_events
    "$<TARGET_FILE:studio_event_source>" "$<TARGET_FILE:studio_native_relay>" "$<TARGET_FILE:studio_native_aggregate>")
  set_tests_properties(studio.native.events PROPERTIES TIMEOUT 30)
  add_executable(studio_command_tape tests/native/Tape.cpp)
  target_link_libraries(studio_command_tape PRIVATE studio_runtime EnTT::EnTT)
  set_target_properties(studio_command_tape PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_command_tape studio_native_relay studio_native_aggregate studio_native_device)
  add_test(NAME studio.native.command_tape COMMAND studio_command_tape
    "$<TARGET_FILE:studio_native_relay>" "$<TARGET_FILE:studio_native_aggregate>" "$<TARGET_FILE:studio_native_device>"
    "${PROJECT_SOURCE_DIR}/authoring/studio.ir.json" "${CMAKE_CURRENT_BINARY_DIR}/command-tape")
  set_tests_properties(studio.native.command_tape PROPERTIES TIMEOUT 40)
  add_executable(studio_record_pages tests/native/RecordInputs.cpp)
  target_link_libraries(studio_record_pages PRIVATE studio_runtime)
  set_target_properties(studio_record_pages PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_test(NAME studio.native.record_pages COMMAND studio_record_pages)
  set_tests_properties(studio.native.record_pages PROPERTIES TIMEOUT 30 ENVIRONMENT "VK_LAYER_VALIDATE_SYNC=1")
  function(studio_native_project test script)
    add_test(NAME studio.native.${test} COMMAND "${CMAKE_COMMAND}" -E env
    "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
    "${Python3_EXECUTABLE}" -X utf8 -B "${PROJECT_SOURCE_DIR}/tests/native/${script}.py"
    --host "$<TARGET_FILE:studio_host>" --node "${STUDIO_CONTRACT_NODE}"
    --relay "$<TARGET_FILE:studio_native_relay>" --aggregate "$<TARGET_FILE:studio_native_aggregate>" ${ARGN})
    set_tests_properties(studio.native.${test} PROPERTIES TIMEOUT 120)
  endfunction()
  studio_native_project(ports ports --provider "${STUDIO_PHYSICS_PROVIDER}")
  studio_native_project(records ports --records --provider "${STUDIO_PHYSICS_PROVIDER}")
  if(NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
    # The command tape comparison includes the fixed solver's chosen input.
    studio_native_project(command_replay tape --device "$<TARGET_FILE:studio_native_device>"
      --coordinates "$<TARGET_FILE:studio_native_coordinates>")
    studio_native_project(command_shutters tape --shutters --device "$<TARGET_FILE:studio_native_device>"
      --coordinates "$<TARGET_FILE:studio_native_coordinates>")
  endif()
  if(TARGET studio_gpu_exchange)
    function(studio_external_records name)
      add_test(NAME studio.native.${name} COMMAND "${CMAKE_COMMAND}" -E env
        "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
        "${Python3_EXECUTABLE}" -X utf8 -B "${PROJECT_SOURCE_DIR}/tests/native/device.py"
        --host "$<TARGET_FILE:studio_host>" --node "${STUDIO_CONTRACT_NODE}"
        --provider "${STUDIO_PHYSICS_PROVIDER}"
        --writer "$<TARGET_FILE:studio_gpu_exchange>" --module "$<TARGET_FILE:studio_native_device>" ${ARGN})
      set_tests_properties(studio.native.${name} PROPERTIES TIMEOUT 125 SKIP_RETURN_CODE 77)
    endfunction()
    studio_external_records(device)
    studio_external_records(late_device --late)
    studio_external_records(mixed --burst 32 --bias "$<TARGET_FILE:studio_native_bias>" --relay "$<TARGET_FILE:studio_native_relay>")
  endif()
  add_test(NAME studio.native.lifecycle COMMAND studio_native_runtime "$<TARGET_FILE:studio_native_observer>")
  set_tests_properties(studio.native.lifecycle PROPERTIES TIMEOUT 30)
  add_executable(studio_native_host tests/native/Host.cpp)
  target_link_libraries(studio_native_host PRIVATE studio_player)
  set_target_properties(studio_native_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
  add_dependencies(studio_native_host shaders content studio_native_coordinates studio_native_observer)
  function(studio_native_input check)
    add_test(NAME studio.native.${check} COMMAND "${CMAKE_COMMAND}" -E env
      "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
      "STUDIO_TEST_INPUT=$<TARGET_FILE:studio_native_coordinates>"
      "STUDIO_TEST_OBSERVER=$<TARGET_FILE:studio_native_observer>"
      "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/native/${check}.py"
      --player "$<TARGET_FILE:studio_native_host>" --node "${STUDIO_CONTRACT_NODE}" ${ARGN})
    set_tests_properties(studio.native.${check} PROPERTIES TIMEOUT 210)
  endfunction()
  if(NOT STUDIO_PHYSICS_PROVIDER STREQUAL "NONE")
    studio_native_input(interaction)
    target_sources(studio_native_host PRIVATE tests/native/ContactProbe.cpp)
    target_compile_definitions(studio_native_host PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
      STUDIO_SOLVER_${STUDIO_PHYSICS_PROVIDER})
    add_test(NAME studio.native.contacts COMMAND "${CMAKE_COMMAND}" -E env
      "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}" "VK_ADD_LAYER_PATH=${SDK}/Bin"
      "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/native/contacts.py"
      --player "$<TARGET_FILE:studio_native_host>" --node "${STUDIO_CONTRACT_NODE}")
    set_tests_properties(studio.native.contacts PROPERTIES TIMEOUT 180)
  endif()
  studio_native_input(activation --provider "${STUDIO_PHYSICS_PROVIDER}")
endif()
