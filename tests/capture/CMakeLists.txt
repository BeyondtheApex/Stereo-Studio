cmake_minimum_required(VERSION 3.22)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(CaptureTests LANGUAGES CXX)
    include(CTest)
    set(STUDIO_CAPTURE_TESTS OFF CACHE BOOL "" FORCE)
    set(STUDIO_WORK "${CMAKE_CURRENT_SOURCE_DIR}/../../../engine-work" CACHE PATH "Local dependency root")
    set(ENKITS_BUILD_C_INTERFACE OFF CACHE BOOL "" FORCE)
    set(ENKITS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    add_subdirectory("${STUDIO_WORK}/deps/enki" enkiTS EXCLUDE_FROM_ALL)
    add_subdirectory("../../src/capture" capture-module)
endif()
add_executable(studio_capture_regression CaptureRegression.cpp)
add_executable(studio_sequence_regression SequenceRegression.cpp)
add_executable(studio_sensor_regression SensorRegression.cpp)
add_executable(studio_shutter_regression ShutterRegression.cpp)
target_link_libraries(studio_shutter_regression PRIVATE studio_capture)
target_link_libraries(studio_sensor_regression PRIVATE studio_capture enkiTS)
if(TARGET studio_contracts)
    target_link_libraries(studio_sensor_regression PRIVATE studio_contracts)
    target_compile_definitions(studio_sensor_regression PRIVATE STUDIO_CAMERA_IR=1)
else()
    find_path(STUDIO_SENSOR_JSON_INCLUDE nlohmann/json.hpp
        HINTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../engine-work/deps/json/single_include")
    if(STUDIO_SENSOR_JSON_INCLUDE)
        target_sources(studio_sensor_regression PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../src/contracts/generated/OutputsJson.cpp")
        target_include_directories(studio_sensor_regression PRIVATE "${STUDIO_SENSOR_JSON_INCLUDE}" "${CMAKE_CURRENT_SOURCE_DIR}/../../src")
        target_compile_definitions(studio_sensor_regression PRIVATE STUDIO_CAMERA_IR=1)
    endif()
endif()
target_link_libraries(studio_sequence_regression PRIVATE studio_capture)
target_link_libraries(studio_capture_regression PRIVATE studio_capture)
target_compile_features(studio_capture_regression PRIVATE cxx_std_23)
if(MSVC)
    target_compile_options(studio_shutter_regression PRIVATE /W4 /utf-8 /permissive-)
    target_compile_options(studio_sensor_regression PRIVATE /W4 /utf-8 /permissive-)
    target_compile_options(studio_capture_regression PRIVATE /W4 /utf-8 /permissive-)
    target_compile_options(studio_sequence_regression PRIVATE /W4 /utf-8 /permissive-)
endif()
add_test(NAME studio_sensor_regression COMMAND studio_sensor_regression "${CMAKE_CURRENT_BINARY_DIR}/runs")
add_test(NAME studio_shutter_regression COMMAND studio_shutter_regression "${CMAKE_CURRENT_BINARY_DIR}/runs")
set_tests_properties(studio_shutter_regression PROPERTIES TIMEOUT 45)
set_tests_properties(studio_sensor_regression PROPERTIES TIMEOUT 45)
add_test(NAME studio_capture_regression COMMAND studio_capture_regression "${CMAKE_CURRENT_BINARY_DIR}/runs")
add_test(NAME studio_sequence_regression COMMAND studio_sequence_regression "${CMAKE_CURRENT_BINARY_DIR}/runs")
set_tests_properties(studio_sequence_regression PROPERTIES TIMEOUT 45)
set_tests_properties(studio_capture_regression PROPERTIES TIMEOUT 45)
set(STUDIO_CAMERA_PYTHON "" CACHE FILEPATH "Optional Python with numpy, OpenEXR, rawpy and tifffile")
if(STUDIO_CAMERA_PYTHON)
    add_test(NAME studio_camera_photometry
        COMMAND "${STUDIO_CAMERA_PYTHON}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_photometry.py")
    add_test(NAME studio_shutter_decode
        COMMAND "${STUDIO_CAMERA_PYTHON}" -B "${CMAKE_CURRENT_SOURCE_DIR}/shutter_decode.py"
            "$<TARGET_FILE:studio_shutter_regression>" "${CMAKE_CURRENT_BINARY_DIR}/decode")
    set_tests_properties(studio_shutter_decode PROPERTIES TIMEOUT 90)
    add_test(NAME studio_sensor_decode
        COMMAND "${STUDIO_CAMERA_PYTHON}" -B "${CMAKE_CURRENT_SOURCE_DIR}/sensor_decode.py"
            "$<TARGET_FILE:studio_sensor_regression>" "${CMAKE_CURRENT_BINARY_DIR}/decode")
    set_tests_properties(studio_sensor_decode PROPERTIES TIMEOUT 90)
    add_test(NAME studio_sequence_decode
        COMMAND "${STUDIO_CAMERA_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/sequence_decode.py"
            "$<TARGET_FILE:studio_sequence_regression>" "${CMAKE_CURRENT_BINARY_DIR}/decode")
    set_tests_properties(studio_sequence_decode PROPERTIES TIMEOUT 60)
    add_test(NAME studio_capture_decode
        COMMAND "${STUDIO_CAMERA_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/verify.py" --run
            "$<TARGET_FILE:studio_capture_regression>" "${CMAKE_CURRENT_BINARY_DIR}/decode")
    set_tests_properties(studio_capture_decode PROPERTIES TIMEOUT 90)
endif()

# Match the pinned offline authoring SDK when available. Stand-alone C++ builds need no Node.
find_program(STUDIO_SENSOR_NODE node)
find_file(STUDIO_SENSOR_TSC NAMES tsc
    PATHS "${STUDIO_WORK}/authoring/node_modules/typescript/bin"
          "${CMAKE_CURRENT_SOURCE_DIR}/../../../engine-work/authoring/node_modules/typescript/bin"
    NO_DEFAULT_PATH)
if(STUDIO_SENSOR_NODE AND STUDIO_SENSOR_TSC)
    # tsc follows the generated .d.cts declaration but does not emit its
    # runtime validator. Mirror the offline SDK's package layout in this fixture.
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../../authoring/generated/checks.cjs"
                   "${CMAKE_CURRENT_BINARY_DIR}/ts/authoring/generated/checks.cjs" COPYONLY)
    add_test(NAME studio_sensor_types
        COMMAND "${STUDIO_SENSOR_NODE}" "${STUDIO_SENSOR_TSC}" --strict --target es2022
                --module commonjs --noUncheckedIndexedAccess --noUnusedLocals --noUnusedParameters
                --rootDir "${CMAKE_CURRENT_SOURCE_DIR}/../.."
                --outDir "${CMAKE_CURRENT_BINARY_DIR}/ts" "${CMAKE_CURRENT_SOURCE_DIR}/SensorTypes.ts")
    add_test(NAME studio_sensor_sdk
        COMMAND "${STUDIO_SENSOR_NODE}" "${CMAKE_CURRENT_BINARY_DIR}/ts/tests/capture/SensorTypes.js")
    set_tests_properties(studio_sensor_types PROPERTIES FIXTURES_SETUP camera_sdk TIMEOUT 45)
    set_tests_properties(studio_sensor_sdk PROPERTIES FIXTURES_REQUIRED camera_sdk TIMEOUT 15)
endif()
