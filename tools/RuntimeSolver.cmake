# An optional headless client. The solver ABI uses Vulkan handle types and
# vectors even for CPU poses. Headers suffice. No Vulkan loader, shader tools,
# window system, SDK import libraries, or implementation are required here.
find_path(STUDIO_SOLVER_HEADERS vulkan/vulkan_core.h HINTS "$ENV{VULKAN_SDK}/Include" REQUIRED)
find_path(STUDIO_SOLVER_GLM glm/vec3.hpp HINTS "$ENV{VULKAN_SDK}/Include" REQUIRED)
add_library(Vulkan::Headers INTERFACE IMPORTED GLOBAL)
set_property(TARGET Vulkan::Headers PROPERTY INTERFACE_INCLUDE_DIRECTORIES "${STUDIO_SOLVER_HEADERS}")
add_library(glm::glm INTERFACE IMPORTED GLOBAL)
set_property(TARGET glm::glm PROPERTY INTERFACE_INCLUDE_DIRECTORIES "${STUDIO_SOLVER_GLM}")
# No implicit live provider. The trusted host may still resolve a DLL explicitly.
set(STUDIO_PHYSICS_PROVIDER "NONE")
add_subdirectory(src/physics)
