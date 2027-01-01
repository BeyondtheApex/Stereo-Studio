# Independent consumer of the same rendering library as Bistro.
add_executable(planet host.cpp)
target_link_libraries(planet PRIVATE studio_renderer studio_json)
set_target_properties(planet PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
