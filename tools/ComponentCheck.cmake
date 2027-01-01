# Inspect the final generated build graph, including additions made after
# this function returns. Test a real linked consumer as well as each archive.
function(studio_check_component name executable)
  set(manifest "${CMAKE_CURRENT_BINARY_DIR}/${name}-boundary-$<CONFIG>.txt")
  set(rows "")
  foreach(target IN LISTS ARGN)
    foreach(field IN ITEMS SOURCES LINK_LIBRARIES INTERFACE_LINK_LIBRARIES MANUALLY_ADDED_DEPENDENCIES)
      string(APPEND rows "${target}|${field}|$<TARGET_PROPERTY:${target},${field}>\n")
    endforeach()
  endforeach()
  file(GENERATE OUTPUT "${manifest}" CONTENT "${rows}")
  add_test(NAME studio.${name}.boundary COMMAND Python3::Interpreter -B
    "${PROJECT_SOURCE_DIR}/tests/component_boundary.py" "${name}" "${manifest}" "$<TARGET_FILE:${executable}>")
endfunction()
