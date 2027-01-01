# Optional local diagnostics for independent renderer hosts. The player
# keeps its own runtime, command routing, bus and mailbox implementation.
if(NOT WIN32)
  message(FATAL_ERROR "The standalone control transport requires Windows named pipes")
endif()
if(NOT EXISTS "${DEPS}/spsc/include/rigtorp/SPSCQueue.h")
  message(FATAL_ERROR "Prepare locked control dependencies with tools/fetch.py --renderer-control")
endif()
find_package(Git REQUIRED)
file(READ "${PROJECT_SOURCE_DIR}/dependencies.json" studio_dependencies)
string(JSON expected GET "${studio_dependencies}" spsc 1)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${DEPS}/spsc" rev-parse HEAD
  OUTPUT_VARIABLE actual OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT actual STREQUAL expected)
  message(FATAL_ERROR "SPSCQueue differs from dependencies.json")
endif()
add_subdirectory("${DEPS}/spsc" "${CMAKE_CURRENT_BINARY_DIR}/spsc" EXCLUDE_FROM_ALL SYSTEM)

add_library(studio_control_port STATIC
  src/runtime/control/Pipe.cpp src/runtime/control/Protocol.cpp src/contracts/generated/OutputsJson.cpp)
target_compile_features(studio_control_port PUBLIC cxx_std_23)
target_include_directories(studio_control_port PUBLIC "${src}")
target_link_libraries(studio_control_port PUBLIC SPSCQueue::SPSCQueue PRIVATE studio_json advapi32)
target_compile_definitions(studio_control_port PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
if(MSVC)
  target_compile_options(studio_control_port PRIVATE /utf-8 /Zc:__cplusplus /permissive- /EHsc /bigobj /Zc:preprocessor)
endif()
if(STUDIO_CONTRACT_NODE)
  add_custom_target(studio_check_port_bindings
    COMMAND "${STUDIO_CONTRACT_NODE}" "${PROJECT_SOURCE_DIR}/contracts/check.mjs"
    COMMENT "Checking control contract fingerprints (offline)" VERBATIM)
  add_dependencies(studio_control_port studio_check_port_bindings)
endif()

add_executable(studio_control_host tests/runtime/ControlHost.cpp)
target_link_libraries(studio_control_host PRIVATE studio_control_port)
set_target_properties(studio_control_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_test(NAME studio.renderer.control COMMAND Python3::Interpreter -B
  "${PROJECT_SOURCE_DIR}/tests/runtime/standalone_control.py" "$<TARGET_FILE:studio_control_host>")
set_tests_properties(studio.renderer.control PROPERTIES TIMEOUT 25)
