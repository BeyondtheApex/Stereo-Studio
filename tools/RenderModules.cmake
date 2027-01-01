# Selected native render extensions live entirely inside the standalone
# renderer. Runtime world tasks, the player and window SDKs are not required.
target_sources(studio_renderer PRIVATE
  src/renderer/modules/Manifest.cpp src/renderer/modules/Imports.cpp src/renderer/modules/Library.cpp)

# Do not link the renderer or its dependencies into these DLLs.
set(passTests "tests/gpu/renderer/modules")
function(studio_pass_counter suffix value)
  add_library(render_counter_${suffix} SHARED "${passTests}/Counter.cpp")
  target_compile_definitions(render_counter_${suffix} PRIVATE STUDIO_COUNTER=${value})
endfunction()
function(studio_pass_probe suffix counter bias)
  add_library(render_probe_${suffix} MODULE "${passTests}/Probe.cpp")
  target_compile_definitions(render_probe_${suffix} PRIVATE STUDIO_BIAS=${bias})
  target_link_libraries(render_probe_${suffix} PRIVATE render_counter_${counter})
endfunction()
studio_pass_counter(a 40)
studio_pass_counter(b 80)
studio_pass_probe(a a 1)
studio_pass_probe(b a 2)
studio_pass_probe(c b 3)
if(MSVC)
  target_compile_definitions(render_probe_b PRIVATE STUDIO_DELAY=1)
  target_link_libraries(render_probe_b PRIVATE delayimp)
  target_link_options(render_probe_b PRIVATE /DELAYLOAD:render_counter_a.dll /DELAY:UNLOAD)
endif()
add_executable(studio_render_loader "${passTests}/Load.cpp")
target_link_libraries(studio_render_loader PRIVATE studio_renderer)
set_target_properties(studio_render_loader PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${AppBin}")
add_dependencies(studio_render_loader render_probe_a render_probe_b render_probe_c)
if(STUDIO_CONTRACT_NODE)
  add_test(NAME studio.renderer.packages COMMAND Python3::Interpreter -B -X utf8
    "${PROJECT_SOURCE_DIR}/${passTests}/packages.py" --node "${STUDIO_CONTRACT_NODE}"
    --probe "$<TARGET_FILE:studio_render_loader>"
    --helpers "$<TARGET_FILE:render_counter_a>" "$<TARGET_FILE:render_counter_b>"
    --libraries "$<TARGET_FILE:render_probe_a>" "$<TARGET_FILE:render_probe_b>" "$<TARGET_FILE:render_probe_c>")
  set_tests_properties(studio.renderer.packages PROPERTIES TIMEOUT 90)
endif()
