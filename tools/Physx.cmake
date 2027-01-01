# Loaded only for a build that provides the actual PhysX solver.
set(PX_ROOT "${DEPS}/px/physx")
file(GLOB_RECURSE _pxbins "${STUDIO_WORK}/build/px/lib/bin/*/release/PhysX_64.lib")
list(LENGTH _pxbins n)
if(NOT n EQUAL 1)
  message(FATAL_ERROR "Run tools/physics-build.ps1 first")
endif()
list(GET _pxbins 0 pxlib)
get_filename_component(PX_BIN "${pxlib}" DIRECTORY)
set(PARITY_FILE "${STUDIO_WORK}/build/px/parity.txt")
if(NOT EXISTS "${PARITY_FILE}")
  message(FATAL_ERROR "Build the pinned PhysX-Vulkan dependency with tools/physics-build.ps1 first")
endif()
set(PARITY_LOCK "${CMAKE_CURRENT_SOURCE_DIR}/tools/physx_lock.py")
execute_process(COMMAND "${Python3_EXECUTABLE}" -B "${PARITY_LOCK}" "${DEPS}/px"
  --release "${STUDIO_WORK}/build/px" "${PX_BIN}"
  OUTPUT_VARIABLE runtime_dlls OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
list(TRANSFORM runtime_dlls PREPEND "${PX_BIN}/")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${PARITY_FILE}" ${runtime_dlls} "${PARITY_LOCK}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_sdk.py"
  "${CMAKE_CURRENT_SOURCE_DIR}/dependencies.json")
set(STUDIO_NATIVE_FEM_CONTACTS ON CACHE BOOL "Use Direct GPU rigid motion for FEM contact")
set(STUDIO_BUILD_PHYSICS_CHECKS ON CACHE BOOL "Build physics contract checks")
set(STUDIO_NATIVE_FEM_CHECK ON CACHE BOOL "Exercise the Direct FEM path")
