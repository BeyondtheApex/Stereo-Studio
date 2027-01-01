target_sources(studio_renderer PRIVATE "${src}/gpu/compute/Visibility.cpp")
set(visibilityShaders "${src}/../shaders/standard/visibility")
foreach(stage IN ITEMS Classify Prefix Scatter)
  string(TOLOWER "${stage}" entry)
  studio_compute_module(studio_renderer "${visibilityShaders}/${stage}.slang"
    "${entry}Visibility" "${entry}Visibility")
  add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${entry}Visibility.inc" APPEND
    DEPENDS "${visibilityShaders}/Block.slangh" "${visibilityShaders}/Prefix.slangh")
endforeach()

studio_kernel_test(studio_visibility_check studio.gpu.visibility Visibility studio_renderer)
studio_graphics_fixture(studio_visibility_check "${src}/../tests/gpu/compute/Visibility.slang"
                        visibility visibility Vertex Fragment)
