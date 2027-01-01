target_sources(studio_runtime PRIVATE
    "${src}/runtime/Behaviors.cpp"
    "${src}/runtime/entities/Candidate.cpp"
    "${src}/runtime/entities/Scene.cpp")
target_link_libraries(studio_runtime PRIVATE EnTT::EnTT)
add_subdirectory(tests/entities)
