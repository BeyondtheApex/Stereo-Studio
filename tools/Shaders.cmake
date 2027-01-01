# The integrated scene library is an offline RenderIR template package.
# No shader compiler or authoring sources are shipped in the player.
set(SHADERS "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
set(SPVDIR "${AppBin}/spv")
if(NOT STUDIO_CONTRACT_NODE)
  message(FATAL_ERROR "Building the scene template library requires Node.js")
endif()
file(GLOB sceneSources CONFIGURE_DEPENDS
  "${SHADERS}/*.slang" "${SHADERS}/*.slangh" "${SHADERS}/style/*.slang" "${SHADERS}/style/*.slangh")
add_custom_command(OUTPUT "${SPVDIR}/templates.json"
  COMMAND "${CMAKE_COMMAND}" -E env "FRAME_WORK=${STUDIO_WORK}" "VULKAN_SDK=${SDK}"
    "${STUDIO_CONTRACT_NODE}" "${PROJECT_SOURCE_DIR}/authoring/build.mjs" --scene-default "${SPVDIR}"
  DEPENDS ${sceneSources} "${SHADERS}/entries.json" "${SHADERS}/native.json"
    "${SHADERS}/standard/BRDF.slangh" "${SHADERS}/standard/Coverage.slangh"
    contracts/generated/gpu.json ${studioRendererCompiler}
    authoring/build.mjs authoring/domain.mjs authoring/locations.ts authoring/diagnostics.mjs authoring/shaders.mjs
    authoring/scene-ports.mjs src/bridge/ScenePorts.hpp "${SHADERS}/probes/FilterPorts.slang"
    authoring/stage.ts authoring/standard/sceneTemplates.ts authoring/style.mjs
  VERBATIM)
# SPIR-V names are content-addressed. Recheck every referenced module even
# when the manifest timestamp is current and the authoring step is skipped.
add_custom_target(shaders
  COMMAND "${STUDIO_CONTRACT_NODE}" "${PROJECT_SOURCE_DIR}/authoring/shaders.mjs" --verify-default "${SPVDIR}"
  DEPENDS "${SPVDIR}/templates.json"
  VERBATIM)
