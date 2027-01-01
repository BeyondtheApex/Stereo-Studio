# Load through -DCMAKE_PROJECT_INCLUDE=... when building a checkout
# without external passes. No source edits are made to that checkout.
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    function(studio_cost_reference)
        add_executable(studio_cost_before "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/Timing.cpp")
        target_compile_definitions(studio_cost_before PRIVATE STUDIO_NO_EXTENSIONS STUDIO_COST_PLAIN)
        target_link_libraries(studio_cost_before PRIVATE studio_renderer)
        set_target_properties(studio_cost_before PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/cost-bin")
    endfunction()
    cmake_language(DEFER CALL studio_cost_reference)
endif()
