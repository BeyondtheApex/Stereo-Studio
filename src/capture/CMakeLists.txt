add_library(studio_capture STATIC Capture.cpp Formats.cpp Sequence.cpp vendor/fpng/fpng.cpp)
target_compile_definitions(studio_capture PRIVATE FPNG_NO_STDIO)
target_link_libraries(studio_capture PRIVATE enkiTS)
target_compile_features(studio_capture PUBLIC cxx_std_23)
target_include_directories(studio_capture PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}")
if(MSVC)
    target_compile_options(studio_capture PRIVATE /W4 /permissive- /utf-8 /fp:precise)
else()
    target_compile_options(studio_capture PRIVATE -Wall -Wextra -Wpedantic -fno-fast-math)
endif()
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    # Clang-cl also defines MSVC, but requires explicit SSE4.1/PCLMUL flags for fpng.
    # Use the portable vendor path without raising the CPU baseline of the engine.
    set_source_files_properties(vendor/fpng/fpng.cpp PROPERTIES
        COMPILE_DEFINITIONS "FPNG_NO_SSE=1;FPNG_USE_UNALIGNED_LOADS=0")
    if(MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set_source_files_properties(vendor/fpng/fpng.cpp PROPERTIES
            COMPILE_OPTIONS "/clang:-fno-strict-aliasing;/clang:-Wno-unused-function")
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        set_source_files_properties(vendor/fpng/fpng.cpp PROPERTIES
            COMPILE_OPTIONS "-fno-strict-aliasing;-Wno-unused-function")
    endif()
endif()
option(STUDIO_CAPTURE_TESTS "Build capture regression executables" OFF)
if(STUDIO_CAPTURE_TESTS)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/capture" "${CMAKE_CURRENT_BINARY_DIR}/regressions")
endif()
