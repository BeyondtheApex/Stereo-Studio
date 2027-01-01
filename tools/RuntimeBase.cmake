# The program ABI, IR, and GPU buffers never use EnTT's internal component ids.
set(STUDIO_ENTT_SOURCE "${DEPS}/entt" CACHE PATH "EnTT source tree at the locked revision")
find_package(Git REQUIRED)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/dependencies.json" studio_dependencies)
string(JSON entt_revision GET "${studio_dependencies}" entt 1)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${STUDIO_ENTT_SOURCE}" rev-parse HEAD
                OUTPUT_VARIABLE entt_commit OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT entt_commit STREQUAL entt_revision)
  message(FATAL_ERROR "EnTT differs from dependencies.json. Rebuild the dependency checkout.")
endif()
add_subdirectory("${STUDIO_ENTT_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}/entt" EXCLUDE_FROM_ALL)
# Different scenes can be under construction at the same time. EnTT's
# process-wide component type counter must be atomic even with a single
# writer per registry. All direct consumers see this definition.
target_compile_definitions(EnTT INTERFACE ENTT_USE_ATOMIC)
string(JSON spsc_revision GET "${studio_dependencies}" spsc 1)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${DEPS}/spsc" rev-parse HEAD
                OUTPUT_VARIABLE spsc_commit OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT spsc_commit STREQUAL spsc_revision)
  message(FATAL_ERROR "SPSCQueue differs from dependencies.json. Rebuild the dependency checkout.")
endif()
add_subdirectory("${DEPS}/spsc" "${CMAKE_CURRENT_BINARY_DIR}/spsc" EXCLUDE_FROM_ALL SYSTEM)

# Shared application and standalone implementation. No renderer, scene,
# controller, platform presentation, solver, or asset decoding in this closure.
add_library(studio_runtime_core STATIC
  src/runtime/native/Runtime.cpp src/runtime/native/Exchange.cpp
  src/runtime/entities/Registry.cpp src/runtime/Host.cpp
  src/contracts/generated/RuntimeIRJson.cpp)
target_compile_features(studio_runtime_core PUBLIC cxx_std_23)
target_include_directories(studio_runtime_core PUBLIC "${src}")
target_link_libraries(studio_runtime_core PUBLIC enkiTS SPSCQueue::SPSCQueue PRIVATE EnTT::EnTT studio_json)
target_compile_definitions(studio_runtime_core PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
if(MSVC)
  target_compile_options(studio_runtime_core PUBLIC /utf-8 /Zc:__cplusplus /permissive- /EHsc /bigobj /Zc:preprocessor)
endif()

add_executable(studio_system_exchange tests/native/Exchange.cpp)
target_link_libraries(studio_system_exchange PRIVATE studio_runtime_core EnTT::EnTT)
set_target_properties(studio_system_exchange PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.native.exchange COMMAND studio_system_exchange)
set_tests_properties(studio.native.exchange PROPERTIES TIMEOUT 20)

add_executable(studio_system_cost tests/native/Costs.cpp)
target_link_libraries(studio_system_cost PRIVATE studio_runtime_core EnTT::EnTT)
set_target_properties(studio_system_cost PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.native.batches COMMAND studio_system_cost --check)
set_tests_properties(studio.native.batches PROPERTIES TIMEOUT 30)

add_library(studio_native_relay MODULE tests/native/Relay.c)
add_library(studio_native_aggregate MODULE tests/native/Aggregate.cpp)
add_library(studio_event_source MODULE tests/native/EventSource.cpp)
add_library(studio_clock_source MODULE tests/native/ClockSource.cpp)
target_compile_features(studio_native_relay PRIVATE c_std_17)
foreach(target studio_native_aggregate studio_event_source studio_clock_source)
  target_compile_features(${target} PRIVATE cxx_std_23)
endforeach()
foreach(target studio_native_relay studio_native_aggregate studio_event_source studio_clock_source)
  target_include_directories(${target} PRIVATE "${src}")
  set_target_properties(${target} PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/native"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/native")
endforeach()

add_executable(studio_runtime_standalone tests/runtime/Standalone.cpp)
target_link_libraries(studio_runtime_standalone PRIVATE studio_runtime_core)
set_target_properties(studio_runtime_standalone PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_dependencies(studio_runtime_standalone studio_native_relay studio_native_aggregate studio_event_source studio_clock_source)
set(runtimeModules
  "$<TARGET_FILE:studio_native_relay>" "$<TARGET_FILE:studio_native_aggregate>"
  "$<TARGET_FILE:studio_event_source>" "$<TARGET_FILE:studio_clock_source>")
add_test(NAME studio.runtime.standalone COMMAND studio_runtime_standalone ${runtimeModules})
set_tests_properties(studio.runtime.standalone PROPERTIES TIMEOUT 30)
set(runtimeCheck "${PROJECT_SOURCE_DIR}/tests/runtime/standalone.py")
add_test(NAME studio.runtime.admission COMMAND Python3::Interpreter -B
  "${runtimeCheck}" --host "$<TARGET_FILE:studio_runtime_standalone>")
set_tests_properties(studio.runtime.admission PROPERTIES TIMEOUT 30)
if(STUDIO_CONTRACT_NODE)
  add_test(NAME studio.runtime.authoring COMMAND Python3::Interpreter -B
    "${runtimeCheck}" --host "$<TARGET_FILE:studio_runtime_standalone>" --modules ${runtimeModules}
    --node "${STUDIO_CONTRACT_NODE}" --author "${PROJECT_SOURCE_DIR}/tests/runtime/Standalone.ts")
  set_tests_properties(studio.runtime.authoring PROPERTIES TIMEOUT 120 ENVIRONMENT "FRAME_WORK=${STUDIO_WORK}")
endif()
include(tools/ComponentCheck.cmake)
studio_check_component(runtime studio_runtime_standalone studio_runtime_core)
